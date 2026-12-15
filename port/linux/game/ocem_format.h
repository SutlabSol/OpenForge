/*
OCEM_FORMAT.H

OpenCE Extended Map (OCEM v1/v2) binary specification.
Designed for both Universal (512k 1:1 triangles across PC/Mobile/Web/Consoles)
and PC UNLIMITED (2M-4M+ 1:1 triangles) with seekable Zstd chunks, quantized
vertices, delta-varint indices, deterministic 1:1 Quantized BVH2 collision,
BLAKE2b stock deduplication, BC1-BC7 textures, and Opus audio.
*/

#ifndef __OCEM_FORMAT_H
#define __OCEM_FORMAT_H

#include <stddef.h>
#include <stdint.h>

/* ---------- cache header markers (Blam 2048-byte compatible header) */

#define OCEM_CACHE_VERSION                 0x4F430261UL /* 'OC' << 16 | 609 */
#define CHIMERA_ZSTD_CACHE_VERSION         0x861A0261UL

#define OCEM_SUBHEADER_OFFSET              0x070U
#define OCEM_SUBHEADER_BYTES               144U
#define OCEM_SUBHEADER_CRC_BYTES           0x58U
#define OCEM_MAX_TOC_ENTRIES               65536U
#define OCEM_MAGIC                         0x4D45434FUL /* "OCEM" little-endian */
#define OCEM_FORMAT_VERSION                1U
#define OCEM_FORMAT_VERSION_MAX            2U
#define OCEM_TOC_ENTRY_BYTES               48U

/* Feature bits stored in ocem_sub_header.feature_flags */
#define OCEM_FLAG_ZSTD_CHUNKS              (1UL << 0)
#define OCEM_FLAG_GPU_MESH                 (1UL << 1)
#define OCEM_FLAG_COLL_BVH                 (1UL << 2)
#define OCEM_FLAG_OPUS_AUDIO               (1UL << 3)
#define OCEM_FLAG_DEDUP_STOCK              (1UL << 4)
#define OCEM_FLAG_BC7_TEXTURES             (1UL << 5)
#define OCEM_FLAG_QUANTIZED_VERTS          (1UL << 6)
#define OCEM_FLAG_DELTA_INDICES            (1UL << 7)
#define OCEM_FLAG_HI_RES_LM_UV             (1UL << 8)
#define OCEM_FLAG_STRIPPED_BSP             (1UL << 9)
#define OCEM_FLAG_MODEL_GEO                (1UL << 10)
#define OCEM_FLAG_TAG_EXT                  (1UL << 11)
#define OCEM_FLAG_TAG_EXT_SIM              (1UL << 12)

/* Model geometry part flag bit indicating OMDL chunk storage */
#define OCEM_MODEL_PART_FLAG_OMDL          (1UL << 16)

/* OCEM v2 virtual offset base for stripped BSP_META reads */
#define COMBINED_OCEM_BSP_BASE             0x78000000UL

/* Profile values for ocem_sub_header.min_profile */
#define OCEM_FILE_PROFILE_UNIVERSAL        0U
#define OCEM_FILE_PROFILE_PC_UNLIMITED     1U

/* Blam tag binding flags / codec IDs for live OCEM chunks (cleared during load conversion) */
#define OCEM_BITMAP_FLAG_TEXTURE_PAGE_BIT  9U  /* bitmap_data.flags (0x0200): pixels_offset = OCEM_CHUNK_TEXTURE_PAGE sub_id */
#define OCEM_BITMAP_FLAG_STOCK_DEDUP_BIT   10U /* bitmap_data.flags (0x0400): pixels resolved via OCEM_CHUNK_STOCK_DEDUP */
#define OCEM_SOUND_FLAG_STOCK_DEDUP_BIT    1U  /* sound_permutation.samples.flags (0x0002): samples resolved via OCEM_CHUNK_STOCK_DEDUP */
#define OCEM_SOUND_COMPRESSION_OPUS        4   /* sound_permutation.compression: samples.file_offset = OCEM_CHUNK_AUDIO_PAGE sub_id */

/* Chunk compression codecs */
enum ocem_codec
{
	_ocem_codec_raw = 0,
	_ocem_codec_zstd = 1,
	_ocem_codec_opus = 2,
	_ocem_codec_bc7_zstd = 3,
	_ocem_codec_mesh_v1 = 4,
	_ocem_codec_bvh_v1 = 5,
	_ocem_codec_model_v1 = 6,
	_ocem_codec_ext_v1 = 7
};

/* TOC chunk kinds */
enum ocem_chunk_type
{
	OCEM_CHUNK_TAG_META = 1,
	OCEM_CHUNK_BSP_META = 2,
	OCEM_CHUNK_BSP_GPU_MESH = 3,
	OCEM_CHUNK_BSP_COLL_BVH = 4,
	OCEM_CHUNK_TEXTURE_PAGE = 5,
	OCEM_CHUNK_AUDIO_PAGE = 6,
	OCEM_CHUNK_STOCK_DEDUP = 7,
	OCEM_CHUNK_MODEL_GEO = 8,
	OCEM_CHUNK_TAG_EXT = 9
};

/* OCEM v2 OMDL / OEXT container constants */
#define OCEM_OMDL_MAGIC              0x4C444D4FUL /* "OMDL" little-endian */
#define OCEM_OMDL_VERSION            1U
#define OCEM_OMDL_HDR_BYTES          32U
#define OCEM_OMDL_PART_BYTES         72U
#define OCEM_OMDL_VERTEX_BYTES       24U

#define OCEM_OEXT_MAGIC              0x5458454FUL /* "OEXT" little-endian */
#define OCEM_OEXT_VERSION            1U
#define OCEM_OEXT_HDR_BYTES          16U
#define OCEM_OEXT_DIR_BYTES          24U
#define OCEM_OEXT_HDR_FLAG_HAS_SIM   1U

#define OCEM_EXT_COMPAT_VISUAL_ONLY  0U
#define OCEM_EXT_COMPAT_GAMEPLAY_SIM 1U

#define OCEM_EXT_TYPE_SHADER_PBR     0x0001U
#define OCEM_EXT_TYPE_MODEL_RIG      0x0002U

#define OCEM_EXT_SHADER_PBR_BYTES    108U
#define OCEM_EXT_MODEL_RIG_HDR_BYTES 40U

/* ---------- in-memory deserialized sub-header & TOC descriptors */

struct ocem_sub_header
{
	uint32_t magic;            /* OCEM_MAGIC */
	uint16_t format_version;   /* OCEM_FORMAT_VERSION (1..2) */
	uint16_t min_profile;      /* 0=Universal, 1=PC UNLIMITED */
	uint32_t feature_flags;    /* OCEM_FLAG_* */
	uint32_t toc_entry_count;  /* number of chunk descriptors in TOC */
	uint64_t toc_offset;       /* 64-bit byte offset of TOC */
	uint64_t toc_bytes;        /* byte length of TOC (48 * toc_entry_count) */
	uint64_t total_file_bytes; /* full file length */
	uint32_t tag_cache_bytes;  /* uncompressed tag heap bytes */
	uint32_t bsp_count;        /* number of structure BSPs */
	uint32_t max_bsp_tris;     /* highest single-BSP triangle count */
	uint32_t max_bvh_tris;     /* highest single-BSP collision tri count */
	uint8_t content_blake2b[32]; /* BLAKE2b-256 over TOC + chunks */
	uint32_t header_crc32;
};

struct ocem_chunk_descriptor
{
	uint32_t chunk_type;       /* enum ocem_chunk_type */
	uint32_t sub_id;           /* bsp_index or page index */
	uint64_t file_offset;      /* 64-bit byte offset from start of file */
	uint64_t compressed_bytes; /* stored payload bytes */
	uint64_t raw_bytes;        /* uncompressed payload bytes */
	uint64_t blake2b_64;       /* first 64 bits of BLAKE2b-256 of raw payload */
	uint16_t codec;            /* enum ocem_codec */
	uint16_t flags;            /* codec-specific flags (e.g. opus channels/rate) */
	uint32_t reserved;
};

/* ---------- GPU Mesh chunk on-disk constants */

#define OCEM_MESH_CHUNK_MAGIC      0x48534D4FUL /* "OMSH" */
#define OCEM_MESH_HEADER_BYTES     24U
#define OCEM_MESH_DESC_BYTES       76U
#define OCEM_PACKED_VERTEX_BYTES   20U

/* ---------- BVH2 Collision chunk on-disk constants */

#define OCEM_BVH_MAGIC             0x4856424FUL /* "OBVH" */
#define OCEM_BVH_HEADER_BYTES      44U
#define OCEM_BVH_NODE_BYTES        16U
#define OCEM_BVH_TRI_BYTES         16U

/* BVH active edge bits (smooth / coplanar seam avoidance) */
#define OCEM_EDGE0_ACTIVE          0x01U
#define OCEM_EDGE1_ACTIVE          0x02U
#define OCEM_EDGE2_ACTIVE          0x04U
#define OCEM_ALL_EDGES_ACTIVE      0x07U

/* ---------- Stock Deduplication record (40 bytes) */

#define OCEM_DEDUP_ENTRY_BYTES     40U

struct ocem_stock_dedup_entry
{
	uint32_t tag_index;
	uint16_t resource_type; /* 1=bitmaps.map, 2=sounds.map, 3=loc.map */
	uint16_t flags;
	uint32_t stock_offset;
	uint32_t stock_size;
	uint8_t blake2b_24[24];
};

/* ---------- portable LE readers / writers */

static __inline uint16_t ocem_le16(uint8_t const *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static __inline int16_t ocem_les16(uint8_t const *p)
{
	return (int16_t)ocem_le16(p);
}

static __inline uint32_t ocem_le32(uint8_t const *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
		((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static __inline uint64_t ocem_le64(uint8_t const *p)
{
	uint64_t lo = (uint64_t)ocem_le32(p);
	uint64_t hi = (uint64_t)ocem_le32(p + 4);
	return lo | (hi << 32);
}

static __inline float ocem_lef32(uint8_t const *p)
{
	union
	{
		uint32_t u;
		float f;
	} u;
	u.u = ocem_le32(p);
	return u.f;
}

static __inline void ocem_w16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xFFU);
	p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static __inline void ocem_w32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xFFU);
	p[1] = (uint8_t)((v >> 8) & 0xFFU);
	p[2] = (uint8_t)((v >> 16) & 0xFFU);
	p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static __inline void ocem_w64(uint8_t *p, uint64_t v)
{
	ocem_w32(p, (uint32_t)(v & 0xFFFFFFFFULL));
	ocem_w32(p + 4, (uint32_t)((v >> 32) & 0xFFFFFFFFULL));
}

static __inline void ocem_wf32(uint8_t *p, float v)
{
	union
	{
		float f;
		uint32_t u;
	} u;
	u.f = v;
	ocem_w32(p, u.u);
}

#endif /* __OCEM_FORMAT_H */
