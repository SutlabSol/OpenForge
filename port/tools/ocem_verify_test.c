/*
OCEM_VERIFY_TEST.C

Standalone end-to-end verification harness for OpenCE Unleashed (Universal & PC UNLIMITED).
Exercises:
- Multi-chunk 524,288 (Universal) & 2,097,152 (PC UNLIMITED) GPU mesh + Zstd round-trip
- Exact 1:1 Quantized BVH2 build, pack, Zstd compress/decompress, & unpack
- 1,000 raycasts, 200 sphere queries, 200 pill sweeps, 100 feature-radius checks
- Coplanar internal edge anti-snagging (active_edges)
- Opus 48kHz stereo audio page decode & BC7 texture page decode
- BLAKE2b-256 stock deduplication lookup
- Profile rejection checks (_cache_file_status_unsupported_profile / -2)
- Chimera Zstd .map transparent decompression
*/

#ifndef OCEM_STANDALONE_TEST
#define OCEM_STANDALONE_TEST 1
#endif

#include "ocem_profile.h"
#include "ocem_format.h"
#include "ocem_codecs.h"
#include "ocem_mesh.h"
#include "ocem_bvh.h"
#include "ocem_model.h"
#include "ocem_tag_ext.h"
#include "ocem_pbr.h"
#include "ocem_cache.h"
#include "cache_file_formats.h"
#include "../third_party/opus/include/opus.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Stubs required by ocem_codecs.c when linked outside full Halo port */
int config_boolean(const char *name)
{
	(void)name;
	return 1;
}

long config_integer(const char *name)
{
	if (strcmp(name, "ocem.lod_bias") == 0)
		return -1;
	if (strcmp(name, "ocem.max_texture_size") == 0)
		return 0;
	return 0;
}

static float terrain_z(float x, float y)
{
	return 2.0f * (float)sin((double)(x * 0.12f)) * (float)cos((double)(y * 0.12f));
}

static int write_entire_file(char const *path, void const *data, uint32_t bytes)
{
	FILE *f = fopen(path, "wb");
	size_t wrote;
	if (!f)
		return 0;
	wrote = fwrite(data, 1, bytes, f);
	fclose(f);
	return wrote == (size_t)bytes;
}

/* Generates a grid_n x grid_n quad terrain split cleanly into 64x64 quad chunks
   (8192 tris per chunk <= 4225 verts per chunk <= 65535 limit).
   grid_n must be a multiple of 64. */
static int generate_terrain_payloads(
	uint32_t grid_n,
	char const *out_mesh_path,
	char const *out_bvh_path,
	char const *out_opus_path,
	char const *out_bc7_path,
	char const *out_dedup_path,
	char const *out_tag_path)
{
	uint32_t const chunk_quads = 64U;
	uint32_t cx_count = grid_n / chunk_quads;
	uint32_t cy_count = grid_n / chunk_quads;
	uint32_t chunk_count = cx_count * cy_count;
	struct ocem_mesh_chunk_cpu *chunks;
	uint32_t cy, cx;
	uint8_t *mesh_buf = NULL;
	uint32_t mesh_bytes = 0;

	uint32_t bvh_vcount = (grid_n + 1U) * (grid_n + 1U);
	uint32_t bvh_tcount = 2U * grid_n * grid_n;
	float *bvh_xyz;
	uint32_t *bvh_idx;
	uint32_t ix, iy;
	struct ocem_bvh bvh;
	uint8_t *bvh_buf = NULL;
	uint32_t bvh_bytes = 0;

	if ((grid_n % chunk_quads) != 0 || chunk_count == 0)
	{
		fprintf(stderr, "grid_n=%u must be divisible by %u\n", grid_n, chunk_quads);
		return 0;
	}

	chunks = (struct ocem_mesh_chunk_cpu *)calloc(chunk_count, sizeof(*chunks));
	if (!chunks)
		return 0;

	for (cy = 0; cy < cy_count; cy++)
	{
		for (cx = 0; cx < cx_count; cx++)
		{
			uint32_t cidx = cy * cx_count + cx;
			struct ocem_mesh_chunk_cpu *ch = &chunks[cidx];
			uint32_t side = chunk_quads + 1U;
			uint32_t vcount = side * side;
			uint32_t icount = chunk_quads * chunk_quads * 6U;
			uint32_t lx, ly;
			uint32_t ip = 0;

			ch->min_xyz[0] = ((float)(cx * chunk_quads) / (float)grid_n) * 100.0f;
			ch->min_xyz[1] = ((float)(cy * chunk_quads) / (float)grid_n) * 100.0f;
			ch->min_xyz[2] = -2.5f;
			ch->max_xyz[0] = ((float)((cx + 1U) * chunk_quads) / (float)grid_n) * 100.0f;
			ch->max_xyz[1] = ((float)((cy + 1U) * chunk_quads) / (float)grid_n) * 100.0f;
			ch->max_xyz[2] = 2.5f;
			ch->uv_min[0] = 0.0f;
			ch->uv_min[1] = 0.0f;
			ch->uv_max[0] = 1.0f;
			ch->uv_max[1] = 1.0f;
			ch->lightmap_index = 0;
			ch->material_index = 0;
			ch->vertex_count = vcount;
			ch->total_index_count = icount;
			ch->lod_first_index[0] = 0;
			ch->lod_index_count[0] = icount;
			ch->lod_first_index[1] = icount;
			ch->lod_index_count[1] = 0;
			ch->lod_first_index[2] = icount;
			ch->lod_index_count[2] = 0;
			ch->vertices = (struct ocem_env_vertex_compressed *)calloc(vcount, sizeof(*ch->vertices));
			ch->lm_vertices = (struct ocem_lm_vertex_compressed *)calloc(vcount, sizeof(*ch->lm_vertices));
			ch->indices = (uint16_t *)malloc((size_t)icount * sizeof(uint16_t));
			if (!ch->vertices || !ch->lm_vertices || !ch->indices)
				return 0;

			for (ly = 0; ly < side; ly++)
			{
				for (lx = 0; lx < side; lx++)
				{
					uint32_t gx = cx * chunk_quads + lx;
					uint32_t gy = cy * chunk_quads + ly;
					float wx = ((float)gx / (float)grid_n) * 100.0f;
					float wy = ((float)gy / (float)grid_n) * 100.0f;
					float wz = terrain_z(wx, wy);
					uint32_t vi = ly * side + lx;

					ch->vertices[vi].px = wx;
					ch->vertices[vi].py = wy;
					ch->vertices[vi].pz = wz;
					ch->vertices[vi].normal_11_11_10 = ocem_pack_vec_11_11_10(0.0f, 0.0f, 1.0f);
					ch->vertices[vi].tangent_11_11_10 = ocem_pack_vec_11_11_10(1.0f, 0.0f, 0.0f);
					ch->vertices[vi].binormal_11_11_10 = ocem_pack_vec_11_11_10(0.0f, 1.0f, 0.0f);
					ch->vertices[vi].u = (float)lx / (float)chunk_quads;
					ch->vertices[vi].v = (float)ly / (float)chunk_quads;
					ch->lm_vertices[vi].incident_11_11_10 = ch->vertices[vi].normal_11_11_10;
					ch->lm_vertices[vi].u = (int16_t)(((int32_t)lx * 32767) / (int32_t)chunk_quads);
					ch->lm_vertices[vi].v = (int16_t)(((int32_t)ly * 32767) / (int32_t)chunk_quads);
				}
			}

			for (ly = 0; ly < chunk_quads; ly++)
			{
				for (lx = 0; lx < chunk_quads; lx++)
				{
					uint16_t v00 = (uint16_t)(ly * side + lx);
					uint16_t v10 = (uint16_t)(ly * side + lx + 1U);
					uint16_t v01 = (uint16_t)((ly + 1U) * side + lx);
					uint16_t v11 = (uint16_t)((ly + 1U) * side + lx + 1U);
					ch->indices[ip++] = v00;
					ch->indices[ip++] = v10;
					ch->indices[ip++] = v11;
					ch->indices[ip++] = v00;
					ch->indices[ip++] = v11;
					ch->indices[ip++] = v01;
				}
			}
		}
	}

	if (!ocem_mesh_pack_bsp(chunks, chunk_count, &mesh_buf, &mesh_bytes))
		return 0;
	for (cx = 0; cx < chunk_count; cx++)
	{
		free(chunks[cx].vertices);
		free(chunks[cx].lm_vertices);
		free(chunks[cx].indices);
	}
	free(chunks);

	if (!write_entire_file(out_mesh_path, mesh_buf, mesh_bytes))
	{
		free(mesh_buf);
		return 0;
	}
	printf("PACKED GPU MESH: chunks=%u tris=%u raw_bytes=%u\n", chunk_count, bvh_tcount, mesh_bytes);
	free(mesh_buf);

	bvh_xyz = (float *)malloc((size_t)bvh_vcount * 3U * sizeof(float));
	bvh_idx = (uint32_t *)malloc((size_t)bvh_tcount * 3U * sizeof(uint32_t));
	if (!bvh_xyz || !bvh_idx)
		return 0;

	for (iy = 0; iy <= grid_n; iy++)
	{
		for (ix = 0; ix <= grid_n; ix++)
		{
			uint32_t vi = iy * (grid_n + 1U) + ix;
			float wx = ((float)ix / (float)grid_n) * 100.0f;
			float wy = ((float)iy / (float)grid_n) * 100.0f;
			bvh_xyz[vi * 3U + 0U] = wx;
			bvh_xyz[vi * 3U + 1U] = wy;
			bvh_xyz[vi * 3U + 2U] = terrain_z(wx, wy);
		}
	}
	{
		uint32_t tp = 0;
		for (iy = 0; iy < grid_n; iy++)
		{
			for (ix = 0; ix < grid_n; ix++)
			{
				uint32_t v00 = iy * (grid_n + 1U) + ix;
				uint32_t v10 = v00 + 1U;
				uint32_t v01 = v00 + (grid_n + 1U);
				uint32_t v11 = v01 + 1U;
				bvh_idx[tp * 3U + 0U] = v00;
				bvh_idx[tp * 3U + 1U] = v10;
				bvh_idx[tp * 3U + 2U] = v11;
				tp++;
				bvh_idx[tp * 3U + 0U] = v00;
				bvh_idx[tp * 3U + 1U] = v11;
				bvh_idx[tp * 3U + 2U] = v01;
				tp++;
			}
		}
	}

	if (!ocem_bvh_build_from_triangles(bvh_xyz, bvh_vcount, bvh_idx, NULL, NULL, bvh_tcount, &bvh))
	{
		free(bvh_xyz);
		free(bvh_idx);
		return 0;
	}
	free(bvh_xyz);
	free(bvh_idx);

	if (!ocem_bvh_pack(&bvh, &bvh_buf, &bvh_bytes))
	{
		ocem_bvh_dispose(&bvh);
		return 0;
	}
	printf("PACKED BVH2: nodes=%u verts=%u tris=%u raw_bytes=%u\n",
		bvh.node_count, bvh.vertex_count, bvh.tri_count, bvh_bytes);
	ocem_bvh_dispose(&bvh);

	if (!write_entire_file(out_bvh_path, bvh_buf, bvh_bytes))
	{
		free(bvh_buf);
		return 0;
	}
	free(bvh_buf);

	/* Synthetic Opus 48kHz stereo audio page ('OAUD' + frames) */
	{
		int err = 0;
		OpusEncoder *enc = opus_encoder_create(48000, 2, OPUS_APPLICATION_AUDIO, &err);
		int16_t pcm[960 * 2];
		uint8_t pkt[400];
		uint8_t page[16 + 4096];
		uint32_t off = 16;
		int f, s;

		if (!enc || err != OPUS_OK)
			return 0;
		for (f = 0; f < 5; f++)
		{
			int nb;
			for (s = 0; s < 960; s++)
			{
				double t = (double)(f * 960 + s) / 48000.0;
				int16_t v = (int16_t)(sin(2.0 * 3.141592653589793 * 440.0 * t) * 14000.0);
				pcm[s * 2 + 0] = v;
				pcm[s * 2 + 1] = v;
			}
			nb = opus_encode(enc, pcm, 960, pkt, sizeof(pkt));
			if (nb <= 0 || off + 2U + (uint32_t)nb > sizeof(page))
			{
				opus_encoder_destroy(enc);
				return 0;
			}
			ocem_w16(page + off, (uint16_t)nb);
			memcpy(page + off + 2, pkt, (size_t)nb);
			off += 2U + (uint32_t)nb;
		}
		opus_encoder_destroy(enc);
		ocem_w32(page + 0, 0x4455414FUL); /* 'OAUD' */
		ocem_w32(page + 4, 48000U);
		ocem_w16(page + 8, 2U);
		ocem_w16(page + 10, 0U);
		ocem_w32(page + 12, off - 16U);
		if (!write_entire_file(out_opus_path, page, off))
			return 0;
	}

	/* Synthetic BC7 4x4 mode-6 uniform RGBA(32, 200, 96, 255) texture page ('OTEX') */
	{
		uint8_t bc7_raw[20 + 16];
		/* BC7 mode 6 (16 bytes): bit 6 = 1 -> byte0 = 0x40; zero remaining bits still decodes validly in bcdec */
		memset(bc7_raw, 0, sizeof(bc7_raw));
		ocem_w32(bc7_raw + 0, 0x5845544FUL); /* 'OTEX' */
		ocem_w32(bc7_raw + 4, 4U);
		ocem_w32(bc7_raw + 8, 4U);
		ocem_w16(bc7_raw + 12, (uint16_t)_ocem_bc_format_bc7);
		ocem_w16(bc7_raw + 14, 0U);
		ocem_w32(bc7_raw + 16, 16U);
		bc7_raw[20] = 0x40U;
		if (!write_entire_file(out_bc7_path, bc7_raw, sizeof(bc7_raw)))
			return 0;
	}

	/* Synthetic Stock Dedup entry verified with BLAKE2b */
	{
		uint8_t dedup[OCEM_DEDUP_ENTRY_BYTES];
		uint8_t digest[32];
		char const *sample = "stock_bitmaps_map_sample_block";

		memset(dedup, 0, sizeof(dedup));
		ocem_blake2b_256(sample, strlen(sample), digest);
		ocem_w32(dedup + 0, 42U);
		ocem_w16(dedup + 4, 1U);
		ocem_w16(dedup + 6, 0U);
		ocem_w32(dedup + 8, 0x12340U);
		ocem_w32(dedup + 12, (uint32_t)strlen(sample));
		memcpy(dedup + 16, digest, 24);
		if (!write_entire_file(out_dedup_path, dedup, sizeof(dedup)))
			return 0;
	}

	/* Synthetic Blam tag_data header ('tags' at +0x24, count=1, base=0x40440000) */
	{
		uint8_t tag_meta[0x28 + 0x20];
		memset(tag_meta, 0, sizeof(tag_meta));
		ocem_w32(tag_meta + 0x00, 0x40440028UL);
		ocem_w32(tag_meta + 0x0C, 1U);
		ocem_w32(tag_meta + 0x24, 0x74616773UL); /* 'tags' */
		if (!write_entire_file(out_tag_path, tag_meta, sizeof(tag_meta)))
			return 0;
	}

	return 1;
}

#ifdef CACHE_FILE_VERSION_OCEM
struct file_ctx
{
	FILE *f;
	uint64_t size;
};

static int cache_source_read(void *ctx, uint64_t off, uint32_t sz, void *buf)
{
	struct file_ctx *fc = (struct file_ctx *)ctx;
	if (!fc || !fc->f || off > fc->size || (uint64_t)sz > fc->size - off)
		return 0;
#ifdef _WIN32
	if (_fseeki64(fc->f, (__int64)off, SEEK_SET) != 0)
		return 0;
#else
	if (fseeko(fc->f, (off_t)off, SEEK_SET) != 0)
		return 0;
#endif
	return fread(buf, 1, sz, fc->f) == sz;
}

static int verify_cache_identify_file_ex(
	char const *path,
	enum cache_file_status expected_status,
	struct cache_file_identity *out_id)
{
	struct file_ctx fc;
	struct cache_file_source src;
	struct cache_file_identity id;
	enum cache_file_status st;
#ifdef _WIN32
	__int64 sz;
#else
	off_t sz;
#endif

	fc.f = fopen(path, "rb");
	if (!fc.f)
		return 0;
#ifdef _WIN32
	if (_fseeki64(fc.f, 0, SEEK_END) != 0 || (sz = _ftelli64(fc.f)) < 0)
	{
		fclose(fc.f);
		return 0;
	}
#else
	if (fseeko(fc.f, 0, SEEK_END) != 0 || (sz = ftello(fc.f)) < 0)
	{
		fclose(fc.f);
		return 0;
	}
#endif
	fc.size = (uint64_t)sz;
	src.context = &fc;
	src.read = cache_source_read;
	src.size = fc.size;
	st = cache_file_identify(&src, &id);
	fclose(fc.f);
	printf("cache_file_identify(%s) -> status=%d (%s), format=%d, min_profile=%u, flags=0x%X, expected=%d\n",
		path, (int)st, cache_file_status_describe(st), (int)id.format,
		(unsigned int)id.ocem_min_profile, (unsigned int)id.ocem_feature_flags,
		(int)expected_status);
	if (out_id)
		*out_id = id;
	return st == expected_status;
}

static int verify_cache_identify_file(char const *path, enum cache_file_status expected_status)
{
	return verify_cache_identify_file_ex(path, expected_status, NULL);
}
#endif /* CACHE_FILE_VERSION_OCEM */

static int test_coplanar_active_edges(void)
{
	/* Two coplanar flat triangles sharing edge (1,0)-(1,1) vs folded wedge */
	float verts_flat[4 * 3] = {
		0.0f, 0.0f, 0.0f,
		1.0f, 0.0f, 0.0f,
		1.0f, 1.0f, 0.0f,
		0.0f, 1.0f, 0.0f,
	};
	uint32_t idx[6] = { 0, 1, 2, 0, 2, 3 };
	struct ocem_bvh bvh;
	int ok;

	if (!ocem_bvh_build_from_triangles(verts_flat, 4, idx, NULL, NULL, 2, &bvh))
		return 0;
	/* Shared diagonal v0-v2 in tri0 is edge2 (CA/v2->v0) and in tri1 is edge0 (AB/v0->v2);
	   coplanar shared seam edge MUST have active bit cleared on at least one side (actually both) */
	ok = ((bvh.tris[0].active_edges & OCEM_EDGE2_ACTIVE) == 0) &&
		 ((bvh.tris[1].active_edges & OCEM_EDGE0_ACTIVE) == 0);
	printf("COPLANAR ACTIVE_EDGES CHECK: tri0=0x%02x tri1=0x%02x ok=%d\n",
		bvh.tris[0].active_edges, bvh.tris[1].active_edges, ok);
	ocem_bvh_dispose(&bvh);
	return ok;
}

static int test_ocem_v2_codecs(void)
{
	struct ocem_model_vertex_input v_a[4];
	struct ocem_model_vertex_input v_b[3];
	uint16_t idx_a[6] = { 0, 1, 2, 2, 1, 3 };
	uint16_t idx_b[3] = { 0, 1, 2 };
	struct ocem_model_part_build_input parts[2];
	uint8_t *omdl_buf = NULL;
	uint32_t omdl_bytes = 0;
	struct ocem_model_table omdl_tbl;
	struct ocem_model_part_desc const *pdesc;
	struct ocem_decoded_model_vertex dec_v[4];
	uint16_t dec_i[6];
	struct ocem_ext_shader_pbr pbr_in;
	struct ocem_ext_shader_pbr pbr_out;
	struct ocem_pbr_eval pbr_ev;
	uint8_t pbr_payload[108];
	uint8_t rig_payload[40 + 8 + 6 + 8 + 8];
	struct ocem_tag_ext_build_record recs[3];
	uint8_t *oext_buf = NULL;
	uint32_t oext_bytes = 0;
	struct ocem_tag_ext_table ext_tbl;
	struct ocem_tag_ext_record_view const *rec;
	struct ocem_ext_model_rig_header rig_hdr;
	uint16_t pal_nodes[8];
	uint16_t pal_count = 0;
	uint8_t sim_payload[4] = { 1, 2, 3, 4 };
	uint8_t hdr2[0x800];
	struct ocem_sub_header sub;
	int probe_rc;
	uint32_t k;

	/* 1. OMDL pack/unpack round-trip (note unsorted order + full datum handle lookup) */
	memset(v_a, 0, sizeof(v_a));
	v_a[0].position[0] = -1.25f; v_a[0].position[1] = 2.5f; v_a[0].position[2] = 0.5f;
	v_a[0].normal[2] = 1.0f; v_a[0].tangent[0] = 1.0f; v_a[0].binormal[1] = 1.0f;
	v_a[0].texcoord[0] = 0.0f; v_a[0].texcoord[1] = 1.0f; v_a[0].node0 = 1; v_a[0].node1 = 2; v_a[0].node0_weight = 0.75f;
	v_a[1] = v_a[0]; v_a[1].position[0] = 3.75f; v_a[1].binormal[1] = -1.0f; v_a[1].node0_weight = 0.25f; /* flipped bitangent */
	v_a[2] = v_a[0]; v_a[2].position[1] = -4.0f; v_a[2].texcoord[0] = 0.5f; v_a[2].texcoord[1] = 0.25f;
	v_a[3] = v_a[0]; v_a[3].position[2] = 5.0f; v_a[3].normal[0] = 0.0f; v_a[3].normal[1] = 1.0f; v_a[3].normal[2] = 0.0f;
	v_a[3].tangent[0] = 0.0f; v_a[3].tangent[1] = 0.0f; v_a[3].tangent[2] = 1.0f;
	v_a[3].binormal[0] = 1.0f; v_a[3].binormal[1] = 0.0f; v_a[3].binormal[2] = 0.0f;

	memset(v_b, 0, sizeof(v_b));
	v_b[0].normal[2] = 1.0f; v_b[0].tangent[0] = 1.0f; v_b[0].binormal[1] = 1.0f; v_b[0].node0_weight = 1.0f;
	v_b[1] = v_b[0]; v_b[1].position[0] = 1.0f;
	v_b[2] = v_b[0]; v_b[2].position[1] = 1.0f;

	parts[0].tag_index = 0xE1740005UL;
	parts[0].geometry_index = 1U;
	parts[0].part_index = 0U;
	parts[0].flags = OCEM_MODEL_PART_FLAG_OMDL;
	parts[0].vertex_count = 4U;
	parts[0].vertices = v_a;
	parts[0].index_count = 6U;
	parts[0].indices = idx_a;

	parts[1].tag_index = 2U;
	parts[1].geometry_index = 0U;
	parts[1].part_index = 0U;
	parts[1].flags = OCEM_MODEL_PART_FLAG_OMDL;
	parts[1].vertex_count = 3U;
	parts[1].vertices = v_b;
	parts[1].index_count = 3U;
	parts[1].indices = idx_b;

	if (!ocem_model_pack(parts, 2U, &omdl_buf, &omdl_bytes))
		return 0;
	if (!ocem_model_unpack(omdl_buf, omdl_bytes, &omdl_tbl))
	{
		free(omdl_buf);
		return 0;
	}
	free(omdl_buf);

	/* Find using low-16-bit absolute index OR full handle */
	pdesc = ocem_model_find_part(&omdl_tbl, 5U, 1U, 0U);
	if (!pdesc || !ocem_model_decode_part_vertices(&omdl_tbl, pdesc, dec_v) ||
		!ocem_model_decode_part_indices(&omdl_tbl, pdesc, dec_i))
	{
		ocem_model_free(&omdl_tbl);
		return 0;
	}
	for (k = 0; k < 6U; k++)
	{
		if (dec_i[k] != idx_a[k])
		{
			ocem_model_free(&omdl_tbl);
			return 0;
		}
	}
	if (fabs((double)(dec_v[1].position[0] - 3.75f)) > 0.002 ||
		dec_v[1].binormal[1] > -0.95f ||
		dec_v[0].nodes[0] != 1 || dec_v[0].nodes[1] != 2 ||
		fabs((double)(dec_v[0].node_weights[0] - 0.75f)) > 0.001)
	{
		ocem_model_free(&omdl_tbl);
		return 0;
	}
	ocem_model_free(&omdl_tbl);

	/* 2. OEXT pack/unpack + SHADER_PBR + MODEL_RIG + GAMEPLAY_SIM gate */
	memset(&pbr_in, 0, sizeof(pbr_in));
	pbr_in.pbr_flags =
		OCEM_PBR_FLAG_ENABLED |
		OCEM_PBR_FLAG_HAS_BASE_COLOR |
		OCEM_PBR_FLAG_HAS_EMISSIVE |
		OCEM_PBR_FLAG_HAS_ORM_FACTORS |
		OCEM_PBR_FLAG_ALPHA_CUTOFF |
		OCEM_PBR_FLAG_SPECULAR_COLOR |
		OCEM_PBR_FLAG_HAS_LIGHTMAP;
	pbr_in.channel_layout = 2U;
	pbr_in.otex_page_ids[OCEM_PBR_TEX_ALBEDO] = 10U;
	pbr_in.otex_page_ids[OCEM_PBR_TEX_NORMAL] = 11U;
	pbr_in.otex_page_ids[OCEM_PBR_TEX_ORM] = 22U;
	pbr_in.otex_page_ids[OCEM_PBR_TEX_EMISSIVE] = 33U;
	pbr_in.otex_page_ids[OCEM_PBR_TEX_DETAIL] = 44U;
	pbr_in.otex_page_ids[OCEM_PBR_TEX_SPECULAR] = 55U;
	pbr_in.otex_page_ids[OCEM_PBR_TEX_LIGHTMAP] = 66U;
	pbr_in.scalars[OCEM_PBR_SCALAR_ROUGHNESS] = 0.85f;
	pbr_in.scalars[OCEM_PBR_SCALAR_METALLIC] = 0.25f;
	pbr_in.scalars[OCEM_PBR_SCALAR_AO_STRENGTH] = 0.90f;
	pbr_in.scalars[OCEM_PBR_SCALAR_NORMAL_SCALE] = 1.25f;
	pbr_in.scalars[OCEM_PBR_SCALAR_BASE_R] = 0.80f;
	pbr_in.scalars[OCEM_PBR_SCALAR_BASE_G] = 0.70f;
	pbr_in.scalars[OCEM_PBR_SCALAR_BASE_B] = 0.60f;
	pbr_in.scalars[OCEM_PBR_SCALAR_BASE_A] = 0.95f;
	pbr_in.scalars[OCEM_PBR_SCALAR_EMISSIVE_R] = 0.40f;
	pbr_in.scalars[OCEM_PBR_SCALAR_EMISSIVE_G] = 0.20f;
	pbr_in.scalars[OCEM_PBR_SCALAR_EMISSIVE_B] = 0.10f;
	pbr_in.scalars[OCEM_PBR_SCALAR_EMISSIVE_INT] = 1.50f;
	pbr_in.scalars[OCEM_PBR_SCALAR_ALPHA_CUTOFF] = 0.50f;
	pbr_in.scalars[OCEM_PBR_SCALAR_SPEC_R] = 0.90f;
	pbr_in.scalars[OCEM_PBR_SCALAR_SPEC_G] = 0.85f;
	pbr_in.scalars[OCEM_PBR_SCALAR_SPEC_B] = 0.75f;
	pbr_in.scalars[OCEM_PBR_SCALAR_SPEC_STRENGTH] = 1.5f;
	if (!ocem_tag_ext_write_shader_pbr(&pbr_in, pbr_payload))
		return 0;

	memset(rig_payload, 0, sizeof(rig_payload));
	ocem_w32(rig_payload + 0x00, 1U);
	ocem_w16(rig_payload + 0x04, 48U);
	ocem_w16(rig_payload + 0x06, 4U);
	ocem_w32(rig_payload + 0x08, 2U);
	ocem_wf32(rig_payload + 0x0C, 1.0f);
	ocem_wf32(rig_payload + 0x10, -2.0f);
	ocem_wf32(rig_payload + 0x1C, 2.0f);
	/* Palette entry 0: geom 0 part 0, 3 nodes */
	ocem_w16(rig_payload + 40, 0U); ocem_w16(rig_payload + 42, 0U); ocem_w16(rig_payload + 44, 3U);
	ocem_w16(rig_payload + 48, 5U); ocem_w16(rig_payload + 50, 12U); ocem_w16(rig_payload + 52, 31U);
	/* Palette entry 1: geom 1 part 2, 4 nodes */
	ocem_w16(rig_payload + 54, 1U); ocem_w16(rig_payload + 56, 2U); ocem_w16(rig_payload + 58, 4U);
	ocem_w16(rig_payload + 62, 7U); ocem_w16(rig_payload + 64, 8U); ocem_w16(rig_payload + 66, 9U); ocem_w16(rig_payload + 68, 40U);

	recs[0].tag_index = 0xE2000009UL; recs[0].group_fourcc = 0x736F736FUL;
	recs[0].ext_type = OCEM_EXT_TYPE_SHADER_PBR; recs[0].compat_class = OCEM_EXT_COMPAT_VISUAL_ONLY;
	recs[0].ext_version = 1U; recs[0].payload = pbr_payload; recs[0].payload_size = 108U;

	recs[1].tag_index = 3U; recs[1].group_fourcc = 0x6D6F6432UL;
	recs[1].ext_type = OCEM_EXT_TYPE_MODEL_RIG; recs[1].compat_class = OCEM_EXT_COMPAT_VISUAL_ONLY;
	recs[1].ext_version = 1U; recs[1].payload = rig_payload; recs[1].payload_size = (uint32_t)sizeof(rig_payload);

	if (!ocem_tag_ext_pack(recs, 2U, &oext_buf, &oext_bytes))
		return 0;
	if (ocem_tag_ext_unpack(oext_buf, oext_bytes, 0, &ext_tbl) != 1)
	{
		free(oext_buf);
		return 0;
	}
	free(oext_buf);

	rec = ocem_tag_ext_find(&ext_tbl, 9U, OCEM_EXT_TYPE_SHADER_PBR);
	if (!rec || !ocem_tag_ext_read_shader_pbr(&ext_tbl, rec, &pbr_out) ||
		pbr_out.pbr_flags != pbr_in.pbr_flags ||
		(pbr_out.pbr_flags & OCEM_PBR_FLAG_HAS_LIGHTMAP) == 0UL ||
		pbr_out.otex_page_ids[OCEM_PBR_TEX_ALBEDO] != 10U ||
		pbr_out.otex_page_ids[OCEM_PBR_TEX_NORMAL] != 11U ||
		pbr_out.otex_page_ids[OCEM_PBR_TEX_ORM] != 22U ||
		pbr_out.otex_page_ids[OCEM_PBR_TEX_EMISSIVE] != 33U ||
		pbr_out.otex_page_ids[OCEM_PBR_TEX_DETAIL] != 44U ||
		pbr_out.otex_page_ids[OCEM_PBR_TEX_SPECULAR] != 55U ||
		pbr_out.otex_page_ids[OCEM_PBR_TEX_LIGHTMAP] != 66U ||
		pbr_out.otex_page_ids[7] != 0U)
	{
		ocem_tag_ext_free(&ext_tbl);
		return 0;
	}
	for (k = 0U; k < 17U; k++)
	{
		if (fabs((double)(pbr_out.scalars[k] - pbr_in.scalars[k])) > 1e-6)
		{
			fprintf(stderr, "SHADER_PBR scalar[%u] round-trip mismatch: got=%f exp=%f\n",
				(unsigned)k, pbr_out.scalars[k], pbr_in.scalars[k]);
			ocem_tag_ext_free(&ext_tbl);
			return 0;
		}
	}
	ocem_pbr_evaluate(&pbr_out, &pbr_ev);
	if (!pbr_ev.active ||
		!pbr_ev.has_otex_slot[OCEM_PBR_TEX_LIGHTMAP] ||
		pbr_ev.otex_page_ids[OCEM_PBR_TEX_LIGHTMAP] != 66U ||
		pbr_ev.has_otex_slot[7] ||
		fabs((double)(pbr_ev.ao_strength - 0.90f)) > 1e-6 ||
		fabs((double)(pbr_ev.normal_scale - 1.25f)) > 1e-6)
	{
		fprintf(stderr, "SHADER_PBR evaluate lightmap/scalar mismatch\n");
		ocem_tag_ext_free(&ext_tbl);
		return 0;
	}
	pbr_out.otex_page_ids[OCEM_PBR_TEX_LIGHTMAP] = 0U;
	ocem_pbr_evaluate(&pbr_out, &pbr_ev);
	if (pbr_ev.has_otex_slot[OCEM_PBR_TEX_LIGHTMAP])
	{
		fprintf(stderr, "SHADER_PBR zero lightmap slot fallback failed\n");
		ocem_tag_ext_free(&ext_tbl);
		return 0;
	}
	rec = ocem_tag_ext_find(&ext_tbl, 3U, OCEM_EXT_TYPE_MODEL_RIG);
	if (!rec || !ocem_tag_ext_read_model_rig_header(&ext_tbl, rec, &rig_hdr) ||
		rig_hdr.total_node_count != 48U ||
		!ocem_tag_ext_find_model_rig_palette(&ext_tbl, rec, 1U, 2U, pal_nodes, 8U, &pal_count) ||
		pal_count != 4U || pal_nodes[3] != 40U)
	{
		ocem_tag_ext_free(&ext_tbl);
		return 0;
	}
	ocem_tag_ext_free(&ext_tbl);

	/* GAMEPLAY_SIM gating test */
	recs[2].tag_index = 12U; recs[2].group_fourcc = 0x6A707421UL;
	recs[2].ext_type = 0x0003U; recs[2].compat_class = OCEM_EXT_COMPAT_GAMEPLAY_SIM;
	recs[2].ext_version = 1U; recs[2].payload = sim_payload; recs[2].payload_size = 4U;
	if (!ocem_tag_ext_pack(recs, 3U, &oext_buf, &oext_bytes))
		return 0;
	if (ocem_tag_ext_unpack(oext_buf, oext_bytes, 0, &ext_tbl) != -2)
	{
		free(oext_buf);
		ocem_tag_ext_free(&ext_tbl);
		return 0;
	}
	if (ocem_tag_ext_unpack(oext_buf, oext_bytes, 1, &ext_tbl) != 1)
	{
		free(oext_buf);
		ocem_tag_ext_free(&ext_tbl);
		return 0;
	}
	ocem_tag_ext_free(&ext_tbl);
	free(oext_buf);

	/* Header feature gate check for OCEM_FLAG_TAG_EXT_SIM */
	memset(hdr2, 0, sizeof(hdr2));
	ocem_w32(hdr2 + 0x00, 0x68656164UL);
	ocem_w32(hdr2 + 0x04, OCEM_CACHE_VERSION);
	ocem_w32(hdr2 + 0x7FC, 0x666F6F74UL);
	memset(&sub, 0, sizeof(sub));
	sub.magic = OCEM_MAGIC;
	sub.format_version = 2U;
	sub.min_profile = 0U;
	sub.feature_flags = OCEM_FLAG_TAG_EXT | OCEM_FLAG_TAG_EXT_SIM;
	sub.toc_entry_count = 1U;
	sub.toc_offset = 0x800ULL;
	sub.toc_bytes = OCEM_TOC_ENTRY_BYTES;
	sub.total_file_bytes = 0x900ULL;
	sub.tag_cache_bytes = 0x100000U;
	ocem_sub_header_serialize(&sub, hdr2 + OCEM_SUBHEADER_OFFSET);
	probe_rc = ocem_probe_header(hdr2, 0x900ULL, NULL, NULL);
	if (probe_rc != (OCEM_ALLOW_TAG_EXT_SIM ? 1 : -2))
	{
		fprintf(stderr, "OCEM v2 SIM header gate failed: got=%d exp=%d\n",
			probe_rc, OCEM_ALLOW_TAG_EXT_SIM ? 1 : -2);
		return 0;
	}

	/* Subheader header_crc32, total_file_bytes, streaming BLAKE2b & OMSH HI_RES_LM_UV checks */
	{
		struct ocem_sub_header sub_crc;
		uint8_t sub_bytes[OCEM_SUBHEADER_BYTES];
		uint32_t computed_crc;
		uint8_t s_payload[64];
		uint8_t h_one[32], h_str[32];
		ocem_blake2b_stream *bst;
		uint8_t omsh24[180];
		struct ocem_bsp_mesh hmesh;
		uint32_t k;

		memset(&sub_crc, 0, sizeof(sub_crc));
		sub_crc.magic = OCEM_MAGIC;
		sub_crc.format_version = 2U;
		sub_crc.min_profile = 0U;
		sub_crc.feature_flags = OCEM_FLAG_TAG_EXT;
		sub_crc.toc_entry_count = 1U;
		sub_crc.toc_offset = 0x800ULL;
		sub_crc.toc_bytes = OCEM_TOC_ENTRY_BYTES;
		sub_crc.total_file_bytes = 0x900ULL;
		sub_crc.tag_cache_bytes = 0x100000U;
		ocem_sub_header_serialize(&sub_crc, sub_bytes);
		computed_crc = ocem_crc32_update(ocem_crc32_update(0U, NULL, 0U), sub_bytes, 0x58U);
		ocem_w32(sub_bytes + 88, computed_crc);
		memcpy(hdr2 + OCEM_SUBHEADER_OFFSET, sub_bytes, OCEM_SUBHEADER_BYTES);

		if (ocem_probe_header(hdr2, 0x900ULL, NULL, NULL) != 1)
		{
			fprintf(stderr, "Valid header_crc32 probe failed\n");
			return 0;
		}
		if (ocem_probe_header(hdr2, 0x880ULL, NULL, NULL) != -1)
		{
			fprintf(stderr, "Truncated total_file_bytes was not rejected\n");
			return 0;
		}
		hdr2[OCEM_SUBHEADER_OFFSET + 88] ^= 0x01U;
		if (ocem_probe_header(hdr2, 0x900ULL, NULL, NULL) != -1)
		{
			fprintf(stderr, "Corrupted header_crc32 was not rejected\n");
			return 0;
		}

		for (k = 0U; k < sizeof(s_payload); k++)
			s_payload[k] = (uint8_t)(k * 7U + 3U);
		ocem_blake2b_256(s_payload, sizeof(s_payload), h_one);
		bst = ocem_blake2b_stream_new();
		if (!bst)
			return 0;
		ocem_blake2b_stream_update(bst, s_payload, 19U);
		ocem_blake2b_stream_update(bst, s_payload + 19U, sizeof(s_payload) - 19U);
		ocem_blake2b_stream_final(bst, h_str);
		if (memcmp(h_one, h_str, 32) != 0)
		{
			fprintf(stderr, "Streaming BLAKE2b mismatch\n");
			return 0;
		}

		memset(omsh24, 0, sizeof(omsh24));
		ocem_w32(omsh24 + 0, OCEM_MESH_CHUNK_MAGIC);
		ocem_w32(omsh24 + 4, 1U);
		ocem_w32(omsh24 + 8, 1U);
		ocem_w32(omsh24 + 12, OCEM_FLAG_HI_RES_LM_UV);
		ocem_wf32(omsh24 + 24 + 12, 1.0f);
		ocem_wf32(omsh24 + 24 + 16, 1.0f);
		ocem_wf32(omsh24 + 24 + 20, 1.0f);
		ocem_wf32(omsh24 + 24 + 32, 1.0f);
		ocem_wf32(omsh24 + 24 + 36, 1.0f);
		ocem_w32(omsh24 + 24 + 44, 3U); /* vertex_count */
		ocem_w32(omsh24 + 24 + 48, 3U); /* lod0 index_count */
		ocem_w32(omsh24 + 24 + 60, 100U); /* v_off */
		ocem_w32(omsh24 + 24 + 64, 72U);  /* v_bytes = 3 * 24 */
		ocem_w32(omsh24 + 24 + 68, 172U); /* i_off */
		ocem_w32(omsh24 + 24 + 72, 3U);   /* i_bytes */
		ocem_w16(omsh24 + 100 + 18, (uint16_t)12345);
		ocem_w16(omsh24 + 100 + 20, (uint16_t)(-23456));
		if (!ocem_mesh_unpack_bsp(omsh24, 175U, &hmesh))
		{
			fprintf(stderr, "HI_RES_LM_UV OMSH unpack failed\n");
			return 0;
		}
		if (hmesh.chunks[0].lm_vertices[0].u != 12345 || hmesh.chunks[0].lm_vertices[0].v != -23456)
		{
			fprintf(stderr, "HI_RES_LM_UV values wrong: (%d, %d)\n",
				(int)hmesh.chunks[0].lm_vertices[0].u, (int)hmesh.chunks[0].lm_vertices[0].v);
			ocem_bsp_mesh_dispose(&hmesh);
			return 0;
		}
		ocem_bsp_mesh_dispose(&hmesh);
	}

	printf("OCEM V2 CODEC SELF-TEST OK (profile=%s, allow_sim=%d)\n",
		OCEM_BUILD_TAG, OCEM_ALLOW_TAG_EXT_SIM);
	return 1;
}

static int verify_ocem_file_cli(char const *path)
{
	uint8_t hdr[0x800];
	FILE *f;
#ifdef _WIN32
	__int64 fsz_i;
#else
	off_t fsz_i;
#endif
	uint64_t fsz;
	int probe;
	struct ocem_container c;
	uint32_t i;

	f = fopen(path, "rb");
	if (!f)
	{
		fprintf(stderr, "VERIFY_FILE OPEN_FAILED: %s\n", path);
		return 1;
	}
#ifdef _WIN32
	if (_fseeki64(f, 0, SEEK_END) != 0 || (fsz_i = _ftelli64(f)) < 0x800 ||
		_fseeki64(f, 0, SEEK_SET) != 0)
#else
	if (fseeko(f, 0, SEEK_END) != 0 || (fsz_i = ftello(f)) < 0x800 ||
		fseeko(f, 0, SEEK_SET) != 0)
#endif
	{
		fclose(f);
		fprintf(stderr, "VERIFY_FILE STAT_FAILED: %s\n", path);
		return 1;
	}
	fsz = (uint64_t)fsz_i;
	if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr))
	{
		fclose(f);
		fprintf(stderr, "VERIFY_FILE HEADER_READ_FAILED: %s\n", path);
		return 1;
	}
	fclose(f);

	probe = ocem_probe_header(hdr, fsz, NULL, NULL);
	if (probe == -2)
	{
		fprintf(stderr, "VERIFY_FILE PROFILE_REJECT (%s): %s\n", OCEM_BUILD_TAG, path);
		return 2;
	}
	if (probe <= 0)
	{
		fprintf(stderr, "VERIFY_FILE BAD_HEADER (probe=%d): %s\n", probe, path);
		return 1;
	}

	if (!ocem_container_open(path, &c))
	{
		fprintf(stderr, "VERIFY_FILE CONTAINER_OPEN_FAILED: %s\n", path);
		return 1;
	}

	printf("VERIFY_FILE OPENED v=%u min_profile=%u flags=0x%lX chunks=%lu\n",
		(unsigned)c.sub.format_version,
		(unsigned)c.sub.min_profile,
		(unsigned long)c.sub.feature_flags,
		(unsigned long)c.sub.toc_entry_count);

	for (i = 0U; i < c.sub.toc_entry_count; i++)
	{
		struct ocem_chunk_descriptor const *d = &c.toc[i];
		uint8_t *raw = NULL;
		uint32_t raw_bytes = 0U;

		if (!ocem_container_read_chunk(&c, d, &raw, &raw_bytes))
		{
			fprintf(stderr, "VERIFY_FILE CHUNK_READ_FAILED type=%u sub=%u\n",
				(unsigned)d->chunk_type, (unsigned)d->sub_id);
			ocem_container_close(&c);
			return 1;
		}
		if (d->chunk_type == OCEM_CHUNK_BSP_META)
		{
			if (raw_bytes < 0x18U || ocem_le32(raw + 0x14U) != 0x73627370UL)
			{
				fprintf(stderr, "VERIFY_FILE BAD_BSP_META sub=%u bytes=%u\n",
					(unsigned)d->sub_id, (unsigned)raw_bytes);
				free(raw);
				ocem_container_close(&c);
				return 1;
			}
		}
		else if (d->chunk_type == OCEM_CHUNK_BSP_GPU_MESH)
		{
			struct ocem_bsp_mesh mesh;
			if (!ocem_mesh_unpack_bsp(raw, raw_bytes, &mesh))
			{
				fprintf(stderr, "VERIFY_FILE BAD_OMSH sub=%u\n", (unsigned)d->sub_id);
				free(raw);
				ocem_container_close(&c);
				return 1;
			}
			ocem_bsp_mesh_dispose(&mesh);
		}
		else if (d->chunk_type == OCEM_CHUNK_BSP_COLL_BVH)
		{
			struct ocem_bvh bvh;
			if (!ocem_bvh_unpack(raw, raw_bytes, &bvh))
			{
				fprintf(stderr, "VERIFY_FILE BAD_OBVH sub=%u\n", (unsigned)d->sub_id);
				free(raw);
				ocem_container_close(&c);
				return 1;
			}
			ocem_bvh_dispose(&bvh);
		}
		else if (d->chunk_type == OCEM_CHUNK_MODEL_GEO)
		{
			struct ocem_model_table tbl;
			uint32_t pi;
			if (!ocem_model_unpack(raw, raw_bytes, &tbl))
			{
				fprintf(stderr, "VERIFY_FILE BAD_OMDL sub=%u\n", (unsigned)d->sub_id);
				free(raw);
				ocem_container_close(&c);
				return 1;
			}
			for (pi = 0U; pi < tbl.part_count; pi++)
			{
				struct ocem_model_part_desc const *p = &tbl.parts[pi];
				struct ocem_decoded_model_vertex *dv = (struct ocem_decoded_model_vertex *)malloc(
					(size_t)p->vertex_count * sizeof(*dv) + 1U);
				uint16_t *di = (uint16_t *)malloc((size_t)p->index_count * sizeof(*di) + 1U);
				if (!dv || !di ||
					!ocem_model_decode_part_vertices(&tbl, p, dv) ||
					!ocem_model_decode_part_indices(&tbl, p, di))
				{
					free(dv);
					free(di);
					ocem_model_free(&tbl);
					free(raw);
					ocem_container_close(&c);
					return 1;
				}
				free(dv);
				free(di);
			}
			ocem_model_free(&tbl);
		}
		else if (d->chunk_type == OCEM_CHUNK_TAG_EXT)
		{
			struct ocem_tag_ext_table ext;
			int rc = ocem_tag_ext_unpack(raw, raw_bytes, OCEM_ALLOW_TAG_EXT_SIM, &ext);
			if (rc == -2)
			{
				fprintf(stderr, "VERIFY_FILE TAG_EXT_SIM_REJECT (%s)\n", OCEM_BUILD_TAG);
				free(raw);
				ocem_container_close(&c);
				return 2;
			}
			if (rc <= 0)
			{
				fprintf(stderr, "VERIFY_FILE BAD_OEXT sub=%u\n", (unsigned)d->sub_id);
				free(raw);
				ocem_container_close(&c);
				return 1;
			}
			ocem_tag_ext_free(&ext);
		}
		free(raw);
	}

	ocem_container_close(&c);
	printf("VERIFY_FILE OK\n");
	return 0;
}

static int run_verification(
	char const *ocem_path,
	uint32_t expected_tris,
	char const *reject_profile_path,
	char const *reject_tris_path,
	char const *chimera_path)
{
#ifdef CACHE_FILE_VERSION_OCEM
	struct cache_file_identity ocem_id;
#endif
	struct ocem_container c;
	struct ocem_chunk_descriptor const *mesh_desc;
	struct ocem_chunk_descriptor const *bvh_desc;
	uint8_t *raw_mesh = NULL;
	uint32_t raw_mesh_bytes = 0;
	struct ocem_bsp_mesh mesh;
	uint8_t *raw_bvh = NULL;
	uint32_t raw_bvh_bytes = 0;
	struct ocem_bvh bvh;
	int16_t *pcm = NULL;
	uint32_t pcm_frames = 0;
	int rate = 0, chans = 0;
	uint8_t *rgba = NULL;
	uint32_t tw = 0, th = 0;
	uint8_t *bgra = NULL;
	uint32_t bw = 0, bh = 0;
	struct ocem_stock_dedup_entry dedup_entry;
	uint32_t i;
	uint32_t ray_hits = 0;
	uint32_t sphere_hits = 0;
	uint32_t pill_hits = 0;
	uint32_t feat_hits = 0;

	printf("PROFILE=%d (%s) MAX_BSP_TRIS=%lu MAX_BVH_TRIS=%lu TAG_CACHE_MIB=%lu\n",
		OCEM_BUILD_PROFILE, OCEM_BUILD_TAG,
		(unsigned long)OCEM_MAX_BSP_TRIANGLES,
		(unsigned long)OCEM_MAX_BVH_TRIANGLES,
		(unsigned long)(OCEM_TAG_CACHE_BYTES >> 20));

#ifdef CACHE_FILE_VERSION_OCEM
	if (!verify_cache_identify_file_ex(ocem_path, _cache_file_status_ok, &ocem_id))
		return 0;
#endif
	if (!ocem_container_open(ocem_path, &c))
	{
		fprintf(stderr, "ocem_container_open failed on %s\n", ocem_path);
		return 0;
	}
#ifdef CACHE_FILE_VERSION_OCEM
	if (ocem_id.ocem_min_profile != c.sub.min_profile ||
		ocem_id.ocem_feature_flags != c.sub.feature_flags)
	{
		fprintf(stderr, "ocem identity metadata mismatch: id=(%u,0x%X) sub=(%u,0x%X)\n",
			(unsigned int)ocem_id.ocem_min_profile, (unsigned int)ocem_id.ocem_feature_flags,
			(unsigned int)c.sub.min_profile, (unsigned int)c.sub.feature_flags);
		ocem_container_close(&c);
		return 0;
	}
#endif

	/* GPU Mesh decompress & unpack */
	mesh_desc = ocem_container_find_chunk(&c, OCEM_CHUNK_BSP_GPU_MESH, 0);
	if (!mesh_desc || !ocem_container_read_chunk(&c, mesh_desc, &raw_mesh, &raw_mesh_bytes))
	{
		fprintf(stderr, "mesh chunk read failed\n");
		ocem_container_close(&c);
		return 0;
	}
	if (!ocem_mesh_unpack_bsp(raw_mesh, raw_mesh_bytes, &mesh))
	{
		fprintf(stderr, "ocem_mesh_unpack_bsp failed\n");
		free(raw_mesh);
		ocem_container_close(&c);
		return 0;
	}
	free(raw_mesh);
	printf("UNPACKED MESH: chunks=%u tris=%u verts=%u (zstd=%llu -> raw=%u, ratio=%.2fx)\n",
		mesh.chunk_count, mesh.total_triangles_lod0, mesh.total_vertices,
		(unsigned long long)mesh_desc->compressed_bytes, raw_mesh_bytes,
		(double)raw_mesh_bytes / (double)mesh_desc->compressed_bytes);
	if (mesh.total_triangles_lod0 != expected_tris)
	{
		ocem_bsp_mesh_dispose(&mesh);
		ocem_container_close(&c);
		return 0;
	}
	ocem_bsp_mesh_dispose(&mesh);

	/* BVH2 decompress & unpack */
	bvh_desc = ocem_container_find_chunk(&c, OCEM_CHUNK_BSP_COLL_BVH, 0);
	if (!bvh_desc || !ocem_container_read_chunk(&c, bvh_desc, &raw_bvh, &raw_bvh_bytes))
	{
		fprintf(stderr, "bvh chunk read failed\n");
		ocem_container_close(&c);
		return 0;
	}
	if (!ocem_bvh_unpack(raw_bvh, raw_bvh_bytes, &bvh))
	{
		fprintf(stderr, "ocem_bvh_unpack failed\n");
		free(raw_bvh);
		ocem_container_close(&c);
		return 0;
	}
	free(raw_bvh);
	printf("UNPACKED BVH2: nodes=%u tris=%u (zstd=%llu -> raw=%u, ratio=%.2fx)\n",
		bvh.node_count, bvh.tri_count,
		(unsigned long long)bvh_desc->compressed_bytes, raw_bvh_bytes,
		(double)raw_bvh_bytes / (double)bvh_desc->compressed_bytes);
	if (bvh.tri_count != expected_tris)
	{
		ocem_bvh_dispose(&bvh);
		ocem_container_close(&c);
		return 0;
	}

	/* 1,000 downward raycasts against analytic surface */
	for (i = 0; i < 1000U; i++)
	{
		float rx = 2.0f + ((float)((i * 73U) % 960U) * 0.1f);
		float ry = 2.0f + ((float)((i * 137U) % 960U) * 0.1f);
		float origin[3];
		float delta[3] = { 0.0f, 0.0f, -20.0f };
		struct ocem_bvh_ray_hit hit;
		float hit_z, exp_z;

		origin[0] = rx;
		origin[1] = ry;
		origin[2] = 10.0f;
		if (!ocem_bvh_raycast_raw(&bvh, 1U /* front */, origin, delta, 1.0f, &hit))
		{
			fprintf(stderr, "Ray %u missed at (%.2f, %.2f)\n", i, rx, ry);
			ocem_bvh_dispose(&bvh);
			ocem_container_close(&c);
			return 0;
		}
		hit_z = origin[2] + hit.t * delta[2];
		exp_z = terrain_z(rx, ry);
		if (fabs((double)(hit_z - exp_z)) > 0.05)
		{
			fprintf(stderr, "Ray %u z mismatch: got=%.4f exp=%.4f\n", i, hit_z, exp_z);
			ocem_bvh_dispose(&bvh);
			ocem_container_close(&c);
			return 0;
		}
		ray_hits++;
	}

	/* 200 sphere overlap checks */
	for (i = 0; i < 200U; i++)
	{
		float center[3];
		uint32_t tris[256], edges[256], verts[256];
		uint32_t tc = 0, ec = 0, vc = 0;
		center[0] = 5.0f + (float)((i * 37U) % 90U);
		center[1] = 5.0f + (float)((i * 53U) % 90U);
		center[2] = terrain_z(center[0], center[1]);
		if (ocem_bvh_sphere_raw(&bvh, center, 1.25f, tris, 256, &tc, edges, 256, &ec, verts, 256, &vc) && tc > 0 && vc > 0)
			sphere_hits++;
	}

	/* 200 swept pill/capsule checks descending onto terrain */
	for (i = 0; i < 200U; i++)
	{
		float px = 4.0f + (float)((i * 41U) % 90U);
		float py = 4.0f + (float)((i * 59U) % 90U);
		float origin[3];
		float delta[3] = { 0.3f, 0.2f, -4.0f };
		float pt = 1.0f, pn[3];
		uint32_t ptri = 0;
		struct ocem_bvh_plane ppl;

		origin[0] = px;
		origin[1] = py;
		origin[2] = terrain_z(px, py) + 2.0f;
		if (ocem_bvh_pill_raw(&bvh, origin, delta, 0.35f, 1.0f, &pt, pn, &ptri, &ppl) && pt > 0.0f && pt < 1.0f)
			pill_hits++;
	}

	/* 100 wider feature-sphere queries */
	for (i = 0; i < 100U; i++)
	{
		float center[3];
		uint32_t tris[512], edges[512], verts[512];
		uint32_t tc = 0, ec = 0, vc = 0;
		center[0] = 10.0f + (float)((i * 19U) % 80U);
		center[1] = 10.0f + (float)((i * 29U) % 80U);
		center[2] = terrain_z(center[0], center[1]);
		if (ocem_bvh_sphere_raw(&bvh, center, 2.0f, tris, 512, &tc, edges, 512, &ec, verts, 512, &vc) && tc >= 2U)
			feat_hits++;
	}

	printf("COLLISION QUERIES: rays=%u/1000 spheres=%u/200 pills=%u/200 features=%u/100\n",
		ray_hits, sphere_hits, pill_hits, feat_hits);
	ocem_bvh_dispose(&bvh);

	if (ray_hits != 1000U || sphere_hits != 200U || pill_hits != 200U || feat_hits != 100U)
	{
		ocem_container_close(&c);
		return 0;
	}

	if (!test_coplanar_active_edges())
	{
		ocem_container_close(&c);
		return 0;
	}

	/* Audio Opus decode */
	if (!ocem_container_decode_audio_page(&c, 0, &pcm, &pcm_frames, &rate, &chans) ||
		rate != 48000 || chans != 2 || pcm_frames < 2000U)
	{
		fprintf(stderr, "Opus audio decode failed\n");
		ocem_free(pcm);
		ocem_container_close(&c);
		return 0;
	}
	printf("OPUS DECODE: rate=%d ch=%d frames=%u\n", rate, chans, pcm_frames);
	ocem_free(pcm);

	/* Texture BC7 decode (RGBA + BGRA swap verification) */
	if (!ocem_container_decode_texture_page(&c, 0, &rgba, &tw, &th) || tw != 4U || th != 4U)
	{
		fprintf(stderr, "BC7 texture decode failed\n");
		ocem_free(rgba);
		ocem_container_close(&c);
		return 0;
	}
	if (!ocem_container_decode_texture_page_ex(&c, 0, 1, &bgra, &bw, &bh) ||
		bw != tw || bh != th ||
		bgra[0] != rgba[2] || bgra[1] != rgba[1] || bgra[2] != rgba[0] || bgra[3] != rgba[3])
	{
		fprintf(stderr, "BC7 BGRA swap decode failed\n");
		ocem_free(rgba);
		ocem_free(bgra);
		ocem_container_close(&c);
		return 0;
	}
	printf("BC7 DECODE: %ux%u rgba0=(%u,%u,%u,%u) bgra0=(%u,%u,%u,%u)\n",
		tw, th, rgba[0], rgba[1], rgba[2], rgba[3], bgra[0], bgra[1], bgra[2], bgra[3]);
	ocem_free(rgba);
	ocem_free(bgra);

	/* Stock dedup BLAKE2b lookup (legacy + exact sub_index) */
	if (!ocem_container_load_stock_dedup(&c) ||
		!ocem_stock_dedup_lookup(&c, 42U, &dedup_entry) ||
		dedup_entry.stock_offset != 0x12340U ||
		!ocem_stock_dedup_lookup_sub(&c, 42U, 1U, 0U, &dedup_entry) ||
		dedup_entry.stock_offset != 0x12340U ||
		ocem_stock_dedup_lookup_sub(&c, 42U, 2U, 0U, &dedup_entry) ||
		ocem_stock_dedup_lookup_sub(&c, 42U, 1U, 1U, &dedup_entry))
	{
		fprintf(stderr, "Stock dedup lookup failed\n");
		ocem_container_close(&c);
		return 0;
	}
	printf("BLAKE2B DEDUP: tag_index=%u res=%u sub=%u offset=0x%X\n",
		dedup_entry.tag_index, dedup_entry.resource_type, dedup_entry.flags, dedup_entry.stock_offset);
	ocem_container_close(&c);

	/* Profile / limit rejection checks */
	if (reject_profile_path && strcmp(reject_profile_path, "-") != 0)
	{
		uint8_t hdr[0x800];
		FILE *rf = fopen(reject_profile_path, "rb");
		int pr;
		if (!rf || fread(hdr, 1, 0x800, rf) != 0x800)
			return 0;
		fclose(rf);
		pr = ocem_probe_header(hdr, 0x10000ULL, NULL, NULL);
		printf("REJECT PROFILE CHECK: probe=%d (expect -2)\n", pr);
		if (pr != -2)
			return 0;
#ifdef CACHE_FILE_VERSION_OCEM
		if (!verify_cache_identify_file(reject_profile_path, _cache_file_status_unsupported_profile))
			return 0;
#endif
	}
	if (reject_tris_path && strcmp(reject_tris_path, "-") != 0)
	{
		uint8_t hdr[0x800];
		FILE *rf = fopen(reject_tris_path, "rb");
		int pr;
		if (!rf || fread(hdr, 1, 0x800, rf) != 0x800)
			return 0;
		fclose(rf);
		pr = ocem_probe_header(hdr, 0x10000ULL, NULL, NULL);
		printf("REJECT TRIS CHECK: probe=%d (expect -2)\n", pr);
		if (pr != -2)
			return 0;
#ifdef CACHE_FILE_VERSION_OCEM
		if (!verify_cache_identify_file(reject_tris_path, _cache_file_status_unsupported_profile))
			return 0;
#endif
	}

	/* Chimera Zstd .map transparent decompress */
	if (chimera_path && strcmp(chimera_path, "-") != 0)
	{
		uint8_t *map_buf = NULL;
		uint32_t map_sz = 0;
		uint32_t ver, flen, clen;
		if (!ocem_chimera_decompress_file(chimera_path, &map_buf, &map_sz))
		{
			fprintf(stderr, "Chimera decompress failed\n");
			return 0;
		}
		ver = ocem_le32(map_buf + 0x04U);
		flen = ocem_le32(map_buf + 0x08U);
		clen = ocem_le32(map_buf + 0x0CU);
		printf("CHIMERA ZSTD DECOMPRESS: size=%u version=%u flen=%u clen=%u\n", map_sz, ver, flen, clen);
		free(map_buf);
		if (ver != 609U || clen != 0U || flen != map_sz)
			return 0;
	}

	if (!test_ocem_v2_codecs())
		return 0;

	return 1;
}

int main(int argc, char **argv)
{
	if (argc == 2 && strcmp(argv[1], "--self-test") == 0)
	{
		return test_ocem_v2_codecs() ? 0 : 1;
	}
	if (argc == 3 && strcmp(argv[1], "--verify-file") == 0)
	{
		return verify_ocem_file_cli(argv[2]);
	}
	if (argc == 9 && strcmp(argv[1], "--gen-payloads") == 0)
	{
		uint32_t grid_n = (uint32_t)strtoul(argv[2], NULL, 10);
		return generate_terrain_payloads(grid_n, argv[3], argv[4], argv[5], argv[6], argv[7], argv[8]) ? 0 : 1;
	}
	if (argc == 7 && strcmp(argv[1], "--verify") == 0)
	{
		uint32_t exp_tris = (uint32_t)strtoul(argv[3], NULL, 10);
		return run_verification(argv[2], exp_tris, argv[4], argv[5], argv[6]) ? 0 : 1;
	}
	fprintf(stderr, "Usage:\n"
		"  ocem_verify_test --self-test\n"
		"  ocem_verify_test --verify-file <ocem>\n"
		"  ocem_verify_test --gen-payloads <grid_n> <mesh> <bvh> <opus> <bc7> <dedup> <tag>\n"
		"  ocem_verify_test --verify <ocem> <expected_tris> <reject_prof|-> <reject_tris|-> <chimera|->\n");
	return 2;
}
