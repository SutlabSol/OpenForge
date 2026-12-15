"""Goal 2 tests: OMSH GPU mesh codecs, chunk packing, profile caps, stripped BSP, and 256/512 lightmap limits."""
import math
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys

import pytest

ROOT = Path(__file__).resolve().parents[1]
GAME = ROOT / "port/linux/game"
SRC = ROOT / "port/linux/src"
THIRD = ROOT / "port/third_party"
_ODST_OCEMU_ENV = os.environ.get("OPENFORGE_TEST_OCEMU", "").strip()
ODST_OCEMU = Path(_ODST_OCEMU_ENV) if _ODST_OCEMU_ENV else None


def _clang():
    clang = shutil.which("clang")
    if clang is None:
        pytest.skip("clang is required for native OCEM mesh tests")
    return clang


def _target_flags():
    if sys.platform == "win32":
        return ["--target=i686-pc-windows-msvc", "-D_CRT_SECURE_NO_WARNINGS"]
    return ["-m32"]


def _build_mesh_harness(tmp_dir: Path, profile: int) -> Path:
    clang = _clang()
    target_flags = _target_flags()
    tmp_dir.mkdir(parents=True, exist_ok=True)

    harness_src = tmp_dir / f"test_ocem_mesh_harness_p{profile}.c"
    exe = tmp_dir / (f"ocem_mesh_p{profile}.exe" if sys.platform == "win32" else f"ocem_mesh_p{profile}")

    harness_code = r"""
#include "ocem_profile.h"
#include "ocem_format.h"
#include "ocem_cache.h"
#include "ocem_mesh.h"
#include "cache_file_formats.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int near_f(float a, float b, float eps) {
    float d = a - b;
    return (d < 0.0f ? -d : d) <= eps;
}

int config_boolean(char const *name) {
    if (!name) return 0;
    if (!strcmp(name, "ocem.enabled")) return 1;
    if (!strcmp(name, "ocem.bvh_collision")) return 1;
    if (!strcmp(name, "ocem.gpu_mesh")) return 1;
    return 0;
}
double config_real(char const *name) { (void)name; return 0.0; }
long config_integer(char const *name) {
    if (name && !strcmp(name, "ocem.max_texture_size")) return 4096L;
    return 0L;
}

typedef struct OpusDecoder OpusDecoder;
OpusDecoder *opus_decoder_create(int fs, int channels, int *error) {
    (void)fs; (void)channels;
    if (error) *error = -1;
    return NULL;
}
int opus_decode(OpusDecoder *st, const unsigned char *data, int len, short *pcm, int frame_size, int decode_fec) {
    (void)st; (void)data; (void)len; (void)pcm; (void)frame_size; (void)decode_fec;
    return -1;
}
void opus_decoder_destroy(OpusDecoder *st) { (void)st; }

static int cmd_codecs(void) {
    /* 1. Octahedral encode/decode across cardinal, diagonal, negative-Z, zero */
    static const float vecs[][3] = {
        {0.0f, 0.0f, 1.0f},
        {0.0f, 0.0f, -1.0f},
        {1.0f, 0.0f, 0.0f},
        {-1.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f},
        {0.267261f, 0.534522f, -0.801784f},
        {-0.421637f, -0.527046f, -0.737865f},
    };
    size_t i;
    for (i = 0; i < sizeof(vecs) / sizeof(vecs[0]); i++) {
        int16_t ox = 0, oy = 0;
        float dx = 0, dy = 0, dz = 0;
        ocem_oct_encode(vecs[i][0], vecs[i][1], vecs[i][2], &ox, &oy);
        ocem_oct_decode(ox, oy, &dx, &dy, &dz);
        if (!near_f(dx, vecs[i][0], 0.002f) ||
            !near_f(dy, vecs[i][1], 0.002f) ||
            !near_f(dz, vecs[i][2], 0.002f)) {
            fprintf(stderr, "oct mismatch #%zu: (%f,%f,%f) vs (%f,%f,%f)\n",
                i, dx, dy, dz, vecs[i][0], vecs[i][1], vecs[i][2]);
            return 1;
        }
    }
    /* Zero vector fallback */
    {
        int16_t ox = 123, oy = 456;
        float dx = 0, dy = 0, dz = 0;
        ocem_oct_encode(0.0f, 0.0f, 0.0f, &ox, &oy);
        if (ox != 0 || oy != 0) return 2;
        ocem_oct_decode(0, 0, &dx, &dy, &dz);
        if (!near_f(dx * dx + dy * dy + dz * dz, 1.0f, 1e-4f)) return 3;
    }

    /* 2. 11:11:10 pack/unpack */
    for (i = 0; i < sizeof(vecs) / sizeof(vecs[0]); i++) {
        uint32_t pk = ocem_pack_vec_11_11_10(vecs[i][0], vecs[i][1], vecs[i][2]);
        float ux = 0, uy = 0, uz = 0;
        ocem_unpack_vec_11_11_10(pk, &ux, &uy, &uz);
        if (!near_f(ux, vecs[i][0], 0.004f) ||
            !near_f(uy, vecs[i][1], 0.004f) ||
            !near_f(uz, vecs[i][2], 0.004f)) {
            fprintf(stderr, "11:11:10 mismatch #%zu\n", i);
            return 4;
        }
    }

    /* 3. HWM delta + ULEB128 index codec */
    {
        static const uint16_t idx[] = {
            0, 1, 2, 2, 1, 3, 500, 1000, 999, 65534, 0, 65534
        };
        uint8_t enc[256];
        uint16_t dec[16];
        uint32_t elen = ocem_encode_delta_indices(idx, 12, enc, sizeof(enc));
        if (elen == 0xFFFFFFFFUL || elen == 0) return 5;
        if (!ocem_decode_delta_indices(enc, elen, 12, 65535, dec)) return 6;
        for (i = 0; i < 12; i++) {
            if (dec[i] != idx[i]) {
                fprintf(stderr, "delta mismatch at %zu: %u != %u\n", i, dec[i], idx[i]);
                return 7;
            }
        }
        /* Truncated stream must fail */
        if (ocem_decode_delta_indices(enc, elen - 1, 12, 65535, dec)) return 8;
        /* Vertex count lower than max index (65534) must fail */
        if (ocem_decode_delta_indices(enc, elen, 12, 65534, dec)) return 9;
    }

    /* 4. Multi-chunk 3-LOD ocem_mesh_pack_bsp -> ocem_mesh_unpack_bsp round-trip */
    {
        struct ocem_mesh_chunk_cpu in_chunks[2];
        struct ocem_env_vertex_compressed v0[4];
        struct ocem_lm_vertex_compressed lm0[4];
        uint16_t ind0[12] = {0, 1, 2, 0, 2, 3,  0, 1, 3,  0, 2, 1};
        struct ocem_env_vertex_compressed v1[3];
        struct ocem_lm_vertex_compressed lm1[3];
        uint16_t ind1[3] = {0, 1, 2};
        uint8_t *packed = NULL;
        uint32_t packed_bytes = 0;
        struct ocem_bsp_mesh out;

        memset(in_chunks, 0, sizeof(in_chunks));
        memset(v0, 0, sizeof(v0));
        memset(lm0, 0, sizeof(lm0));
        v0[0].px = -10.0f; v0[0].py = -5.0f; v0[0].pz = 0.0f; v0[0].u = 0.0f; v0[0].v = 0.0f;
        v0[1].px =  10.0f; v0[1].py = -5.0f; v0[1].pz = 0.0f; v0[1].u = 1.0f; v0[1].v = 0.0f;
        v0[2].px =  10.0f; v0[2].py =  5.0f; v0[2].pz = 2.0f; v0[2].u = 1.0f; v0[2].v = 1.0f;
        v0[3].px = -10.0f; v0[3].py =  5.0f; v0[3].pz = 2.0f; v0[3].u = 0.0f; v0[3].v = 1.0f;
        for (i = 0; i < 4; i++) {
            v0[i].normal_11_11_10 = ocem_pack_vec_11_11_10(0.0f, 0.0f, 1.0f);
            v0[i].tangent_11_11_10 = ocem_pack_vec_11_11_10(1.0f, 0.0f, 0.0f);
            lm0[i].u = (int16_t)(i * 8000);
            lm0[i].v = (int16_t)(16000);
        }
        in_chunks[0].min_xyz[0] = -10.0f; in_chunks[0].min_xyz[1] = -5.0f; in_chunks[0].min_xyz[2] = 0.0f;
        in_chunks[0].max_xyz[0] =  10.0f; in_chunks[0].max_xyz[1] =  5.0f; in_chunks[0].max_xyz[2] = 2.0f;
        in_chunks[0].uv_min[0] = 0.0f; in_chunks[0].uv_min[1] = 0.0f;
        in_chunks[0].uv_max[0] = 1.0f; in_chunks[0].uv_max[1] = 1.0f;
        in_chunks[0].lightmap_index = 2;
        in_chunks[0].material_index = 5;
        in_chunks[0].vertex_count = 4;
        in_chunks[0].lod_first_index[0] = 0; in_chunks[0].lod_index_count[0] = 6;
        in_chunks[0].lod_first_index[1] = 6; in_chunks[0].lod_index_count[1] = 3;
        in_chunks[0].lod_first_index[2] = 9; in_chunks[0].lod_index_count[2] = 3;
        in_chunks[0].total_index_count = 12;
        in_chunks[0].vertices = v0;
        in_chunks[0].lm_vertices = lm0;
        in_chunks[0].indices = ind0;

        memset(v1, 0, sizeof(v1));
        memset(lm1, 0, sizeof(lm1));
        v1[0].px = 1.0f; v1[0].py = 1.0f; v1[0].pz = 1.0f;
        v1[1].px = 2.0f; v1[1].py = 1.0f; v1[1].pz = 1.0f;
        v1[2].px = 1.0f; v1[2].py = 2.0f; v1[2].pz = 1.0f;
        for (i = 0; i < 3; i++) {
            v1[i].normal_11_11_10 = ocem_pack_vec_11_11_10(0.0f, 1.0f, 0.0f);
            v1[i].tangent_11_11_10 = ocem_pack_vec_11_11_10(1.0f, 0.0f, 0.0f);
        }
        in_chunks[1].min_xyz[0] = 1.0f; in_chunks[1].min_xyz[1] = 1.0f; in_chunks[1].min_xyz[2] = 1.0f;
        in_chunks[1].max_xyz[0] = 2.0f; in_chunks[1].max_xyz[1] = 2.0f; in_chunks[1].max_xyz[2] = 1.0f;
        in_chunks[1].uv_max[0] = 1.0f; in_chunks[1].uv_max[1] = 1.0f;
        in_chunks[1].lightmap_index = 250;
        in_chunks[1].material_index = 0;
        in_chunks[1].vertex_count = 3;
        in_chunks[1].lod_index_count[0] = 3;
        in_chunks[1].total_index_count = 3;
        in_chunks[1].vertices = v1;
        in_chunks[1].lm_vertices = lm1;
        in_chunks[1].indices = ind1;

        if (!ocem_mesh_pack_bsp(in_chunks, 2, &packed, &packed_bytes)) return 10;
        if (!ocem_mesh_unpack_bsp(packed, packed_bytes, &out)) return 11;
        if (out.chunk_count != 2 || out.total_triangles_lod0 != 3 || out.total_vertices != 7) return 12;
        if (out.chunks[0].lightmap_index != 2 || out.chunks[1].lightmap_index != 250) return 13;
        if (!near_f(out.chunks[0].vertices[2].px, 10.0f, 0.002f) ||
            !near_f(out.chunks[0].vertices[2].pz, 2.0f, 0.002f)) return 14;
        for (i = 0; i < 12; i++) {
            if (out.chunks[0].indices[i] != ind0[i]) return 15;
        }
        /* Check orthogonal binormal on chunk 0: N=(0,0,1), T=(1,0,0) -> B=(0,1,0) */
        {
            float bx = 0, by = 0, bz = 0;
            ocem_unpack_vec_11_11_10(out.chunks[0].vertices[0].binormal_11_11_10, &bx, &by, &bz);
            if (!near_f(bx, 0.0f, 0.01f) || !near_f(by, 1.0f, 0.01f) || !near_f(bz, 0.0f, 0.01f)) return 16;
        }
        ocem_bsp_mesh_dispose(&out);
        free(packed);
    }

    printf("CODECS_OK\n");
    return 0;
}

static int cmd_caps(void) {
    /* Verify profile limits for chunk count and LOD0 triangle count */
    struct ocem_mesh_chunk_cpu *chunks;
    struct ocem_env_vertex_compressed v[3];
    struct ocem_lm_vertex_compressed lm[3];
    uint16_t ind[3] = {0, 1, 2};
    uint8_t *packed = NULL;
    uint32_t packed_bytes = 0;
    uint32_t i;
    struct ocem_bsp_mesh out;

    /* 4097 chunks exceeds Universal (4096) cleanly; succeeds on PC UNLIMITED (16384) */
    uint32_t n = 4097U;
    chunks = (struct ocem_mesh_chunk_cpu *)calloc(n, sizeof(*chunks));
    if (!chunks) return 20;
    memset(v, 0, sizeof(v));
    memset(lm, 0, sizeof(lm));
    v[1].px = 1.0f;
    v[2].py = 1.0f;
    for (i = 0; i < 3; i++) {
        v[i].normal_11_11_10 = ocem_pack_vec_11_11_10(0.0f, 0.0f, 1.0f);
        v[i].tangent_11_11_10 = ocem_pack_vec_11_11_10(1.0f, 0.0f, 0.0f);
    }
    for (i = 0; i < n; i++) {
        chunks[i].max_xyz[0] = 1.0f; chunks[i].max_xyz[1] = 1.0f;
        chunks[i].uv_max[0] = 1.0f; chunks[i].uv_max[1] = 1.0f;
        chunks[i].vertex_count = 3;
        chunks[i].lod_index_count[0] = 3;
        chunks[i].total_index_count = 3;
        chunks[i].vertices = v;
        chunks[i].lm_vertices = lm;
        chunks[i].indices = ind;
    }

#if OCEM_BUILD_PROFILE == OCEM_PROFILE_UNIVERSAL
    if (ocem_mesh_pack_bsp(chunks, n, &packed, &packed_bytes)) return 21;
    /* Also construct raw OMSH header claiming > 524288 tris on 1 chunk and verify reject */
    {
        uint8_t fake[OCEM_MESH_HEADER_BYTES + OCEM_MESH_DESC_BYTES];
        memset(fake, 0, sizeof(fake));
        ocem_w32(fake + 0, OCEM_MESH_CHUNK_MAGIC);
        ocem_w32(fake + 4, 1U);
        ocem_w32(fake + 8, 1U);
        ocem_w32(fake + OCEM_MESH_HEADER_BYTES + 44, 3U);
        ocem_w32(fake + OCEM_MESH_HEADER_BYTES + 48, (OCEM_UNIVERSAL_MAX_BSP_TRIANGLES + 1U) * 3U);
        ocem_w32(fake + OCEM_MESH_HEADER_BYTES + 60, OCEM_MESH_HEADER_BYTES + OCEM_MESH_DESC_BYTES);
        ocem_w32(fake + OCEM_MESH_HEADER_BYTES + 64, 60U);
        if (ocem_mesh_unpack_bsp(fake, sizeof(fake), &out)) return 22;
    }
#else
    if (!ocem_mesh_pack_bsp(chunks, n, &packed, &packed_bytes)) return 23;
    if (!ocem_mesh_unpack_bsp(packed, packed_bytes, &out)) return 24;
    if (out.chunk_count != n || out.total_triangles_lod0 != n) return 25;
    ocem_bsp_mesh_dispose(&out);
    free(packed);
    /* Header claiming > 16384 chunks must fail even on PC UNLIMITED */
    {
        uint8_t fake[OCEM_MESH_HEADER_BYTES];
        memset(fake, 0, sizeof(fake));
        ocem_w32(fake + 0, OCEM_MESH_CHUNK_MAGIC);
        ocem_w32(fake + 4, 1U);
        ocem_w32(fake + 8, OCEM_MAX_MESH_CHUNKS + 1U);
        if (ocem_mesh_unpack_bsp(fake, sizeof(fake), &out)) return 26;
    }
#endif
    free(chunks);
    printf("CAPS_OK profile=%d\n", OCEM_BUILD_PROFILE);
    return 0;
}

static int cmd_inspect_omsh(const char *path) {
    struct ocem_container c;
    struct ocem_chunk_descriptor const *desc;
    uint8_t *raw = NULL;
    uint32_t raw_bytes = 0;
    struct ocem_bsp_mesh mesh;
    uint32_t i;

    if (!ocem_container_open(path, &c)) {
        printf("OPEN_FAIL\n");
        return 2;
    }
    desc = ocem_container_find_chunk(&c, OCEM_CHUNK_BSP_GPU_MESH, 0);
    if (!desc) {
        ocem_container_close(&c);
        printf("NO_OMSH\n");
        return 3;
    }
    if (!ocem_container_read_chunk(&c, desc, &raw, &raw_bytes)) {
        ocem_container_close(&c);
        printf("READ_FAIL\n");
        return 4;
    }
    if (!ocem_mesh_unpack_bsp(raw, raw_bytes, &mesh)) {
        free(raw);
        ocem_container_close(&c);
        printf("UNPACK_FAIL\n");
        return 5;
    }
    for (i = 0; i < mesh.chunk_count; i++) {
        struct ocem_mesh_chunk_cpu const *ch = &mesh.chunks[i];
        uint32_t k;
        if (!isfinite(ch->min_xyz[0]) || !isfinite(ch->max_xyz[0]) ||
            ch->min_xyz[0] > ch->max_xyz[0] ||
            ch->min_xyz[1] > ch->max_xyz[1] ||
            ch->min_xyz[2] > ch->max_xyz[2]) {
            printf("BAD_AABB chunk=%lu\n", (unsigned long)i);
            return 6;
        }
        for (k = 0; k < ch->vertex_count; k++) {
            if (!isfinite(ch->vertices[k].px) || !isfinite(ch->vertices[k].py) || !isfinite(ch->vertices[k].pz)) {
                printf("BAD_VERT chunk=%lu v=%lu\n", (unsigned long)i, (unsigned long)k);
                return 7;
            }
        }
        for (k = 0; k < ch->total_index_count; k++) {
            if (ch->indices[k] >= ch->vertex_count) {
                printf("BAD_IDX chunk=%lu k=%lu\n", (unsigned long)i, (unsigned long)k);
                return 8;
            }
        }
    }
    printf("OMSH_OK chunks=%lu verts=%lu tris_lod0=%lu raw=%lu\n",
        (unsigned long)mesh.chunk_count,
        (unsigned long)mesh.total_vertices,
        (unsigned long)mesh.total_triangles_lod0,
        (unsigned long)raw_bytes);
    ocem_bsp_mesh_dispose(&mesh);
    free(raw);
    ocem_container_close(&c);
    return 0;
}

struct mem_src {
    uint8_t const *data;
    size_t size;
    uint8_t const *tag_meta;
    uint32_t tag_meta_off;
    uint32_t tag_meta_sz;
    uint8_t const *bsp_meta;
    uint32_t bsp_meta_sz;
};

static int mem_read_cb(void *ctx, uint64_t offset, uint32_t size, void *out) {
    struct mem_src *m = (struct mem_src *)ctx;
    if (size == 0) return 1;
    if (m->tag_meta && offset >= (uint64_t)m->tag_meta_off &&
        (uint64_t)size <= (uint64_t)m->tag_meta_sz &&
        offset - (uint64_t)m->tag_meta_off <= (uint64_t)m->tag_meta_sz - (uint64_t)size) {
        memcpy(out, m->tag_meta + (size_t)(offset - (uint64_t)m->tag_meta_off), (size_t)size);
        return 1;
    }
    if (m->bsp_meta && offset >= (uint64_t)COMBINED_OCEM_BSP_BASE &&
        (uint64_t)size <= (uint64_t)m->bsp_meta_sz &&
        offset - (uint64_t)COMBINED_OCEM_BSP_BASE <= (uint64_t)m->bsp_meta_sz - (uint64_t)size) {
        memcpy(out, m->bsp_meta + (size_t)(offset - (uint64_t)COMBINED_OCEM_BSP_BASE), (size_t)size);
        return 1;
    }
    if (offset > (uint64_t)m->size || (uint64_t)size > (uint64_t)m->size - offset)
        return 0;
    memcpy(out, m->data + (size_t)offset, (size_t)size);
    return 1;
}

static int cmd_load_stripped(const char *path) {
    FILE *fp = fopen(path, "rb");
    long fsz;
    uint8_t *file_buf;
    struct ocem_container cont;
    struct ocem_chunk_descriptor const *td;
    struct ocem_chunk_descriptor const *bd;
    uint8_t *tag_buf = NULL, *bsp_buf = NULL;
    uint32_t tag_bytes = 0, bsp_bytes = 0;
    struct mem_src src;
    struct cache_file_source map;
    struct resource_map *res[NUMBER_OF_RESOURCE_MAP_TYPES];
    uint8_t *tag_cache;
    struct custom_edition_load_report rep;
    enum cache_file_status st;

    if (!fp) return 10;
    fseek(fp, 0, SEEK_END);
    fsz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    file_buf = (uint8_t *)malloc((size_t)fsz);
    if (!file_buf) { fclose(fp); return 11; }
    fread(file_buf, 1, (size_t)fsz, fp);
    fclose(fp);

    if (!ocem_container_open(path, &cont)) { free(file_buf); return 12; }
    td = ocem_container_find_chunk(&cont, OCEM_CHUNK_TAG_META, 0);
    bd = ocem_container_find_chunk(&cont, OCEM_CHUNK_BSP_META, 0);
    if (!td || !ocem_container_read_chunk(&cont, td, &tag_buf, &tag_bytes) ||
        !bd || !ocem_container_read_chunk(&cont, bd, &bsp_buf, &bsp_bytes)) {
        free(tag_buf); free(bsp_buf); ocem_container_close(&cont); free(file_buf);
        return 13;
    }

    memset(&src, 0, sizeof(src));
    src.data = file_buf;
    src.size = (size_t)fsz;
    src.tag_meta = tag_buf;
    src.tag_meta_off = ocem_le32(file_buf + 0x10U);
    src.tag_meta_sz = tag_bytes;
    src.bsp_meta = bsp_buf;
    src.bsp_meta_sz = bsp_bytes;

    map.context = &src;
    map.read = mem_read_cb;
    map.size = (uint64_t)fsz;
    memset(res, 0, sizeof(res));

    tag_cache = (uint8_t *)calloc(1, 0x04000000U);
    if (!tag_cache) return 14;
    memset(&rep, 0, sizeof(rep));
    st = custom_edition_cache_load(&map, res, tag_cache, 0x04000000U, &rep);
    printf("STRIPPED_LOAD=%d bsp_count=%d mats=%d prob=%d loc=0x%x\n",
        (int)st, (int)rep.structure_bsp_count, (int)rep.structure_bsp_materials_checked,
        (int)rep.problem_tag_index, (unsigned)rep.problem_location);
    free(tag_cache);
    free(tag_buf);
    free(bsp_buf);
    ocem_container_close(&cont);
    free(file_buf);
    return st == _cache_file_status_ok ? 0 : 15;
}

int main(int argc, char **argv) {
    if (argc < 2) return 99;
    if (!strcmp(argv[1], "codecs")) return cmd_codecs();
    if (!strcmp(argv[1], "caps")) return cmd_caps();
    if (!strcmp(argv[1], "inspect-omsh") && argc >= 3) return cmd_inspect_omsh(argv[2]);
    if (!strcmp(argv[1], "load-stripped") && argc >= 3) return cmd_load_stripped(argv[2]);
    return 98;
}
"""
    harness_src.write_text(harness_code, encoding="utf-8")

    zlib_objs = []
    for name in ("adler32.c", "crc32.c", "deflate.c", "inffast.c", "inflate.c", "inftrees.c", "trees.c", "zutil.c"):
        obj = tmp_dir / f"zlib_{name}.o"
        if not obj.is_file():
            r = subprocess.run(
                [clang, *target_flags, "-O1", "-w", "-DZ_PREFIX", "-Dz_errmsg=z_port_errmsg",
                 f"-I{THIRD / 'zlib'}", "-c", str(THIRD / "zlib" / name), "-o", str(obj)],
                cwd=str(ROOT), capture_output=True, text=True,
            )
            if r.returncode != 0:
                pytest.fail(f"Failed compiling {name}:\n{r.stdout}\n{r.stderr}")
        zlib_objs.append(str(obj))

    inc_dir = tmp_dir / "inc"
    inc_dir.mkdir(exist_ok=True)
    shutil.copy2(ROOT / "port/linux/include/ocem_profile.h", inc_dir / "ocem_profile.h")
    (inc_dir / "port_config.h").write_text("/* stub */\n", encoding="utf-8")

    # Verify ocem_mesh.c compiles strictly in C89 (gnu89) with -Wall -Wextra -Werror!
    mesh_obj = tmp_dir / f"ocem_mesh_p{profile}.o"
    r_mesh = subprocess.run(
        [clang, *target_flags, "-std=gnu89", "-O1", "-Wall", "-Wextra", "-Werror",
         f"-DOCEM_BUILD_PROFILE={profile}", "-DOCEM_STANDALONE_TEST=1",
         f"-I{inc_dir}", f"-I{GAME}", "-c", str(GAME / "ocem_mesh.c"), "-o", str(mesh_obj)],
        cwd=str(ROOT), capture_output=True, text=True,
    )
    if r_mesh.returncode != 0:
        pytest.fail(f"ocem_mesh.c failed strict gnu89 -Wall -Wextra -Werror (profile={profile}):\n{r_mesh.stdout}\n{r_mesh.stderr}")

    sources = [
        str(harness_src),
        str(mesh_obj),
        str(GAME / "cache_file_formats.c"),
        str(GAME / "ocem_cache.c"),
        str(GAME / "ocem_model.c"),
        str(GAME / "ocem_tag_ext.c"),
        str(SRC / "ocem_codecs.c"),
        str(SRC / "ocem_zstd.c"),
        str(THIRD / "monocypher/monocypher.c"),
        *zlib_objs,
    ]
    ld_flags = ["-fuse-ld=lld"] if sys.platform == "win32" else []
    cmd = [
        clang, *target_flags, *ld_flags, "-O1", "-w",
        f"-DOCEM_BUILD_PROFILE={profile}", "-DOCEM_STANDALONE_TEST=1",
        "-DZ_PREFIX", "-Dz_errmsg=z_port_errmsg",
        f"-I{inc_dir}", f"-I{GAME}", f"-I{SRC}", f"-I{THIRD / 'zlib'}",
        f"-I{THIRD / 'zstd/lib'}", f"-I{THIRD / 'zstd/lib/common'}",
        f"-I{THIRD / 'opus/include'}",
        *sources, "-o", str(exe),
    ]
    r = subprocess.run(cmd, cwd=str(ROOT), capture_output=True, text=True)
    if r.returncode != 0:
        pytest.fail(f"Failed compiling OCEM mesh harness (profile={profile}):\n{r.stdout}\n{r.stderr}")
    return exe


def _build_lightmap_validate_harness(tmp_dir: Path) -> Path:
    clang = _clang()
    target_flags = _target_flags()
    d = tmp_dir / "lm_val"
    d.mkdir(exist_ok=True)
    (d / "cache").mkdir(exist_ok=True)
    (d / "tag_files").mkdir(exist_ok=True)
    shutil.copy2(ROOT / "port/linux/include/ocem_profile.h", d / "ocem_profile.h")
    (d / "cseries.h").write_text("""
#ifndef TEST_CSERIES_H
#define TEST_CSERIES_H
#include <stddef.h>
#include <stdlib.h>
void *val_malloc(size_t s);
void val_free(void *p);
#define malloc val_malloc
#define free val_free
typedef unsigned char byte;
typedef unsigned char boolean;
typedef float real;
#define TRUE 1
#define FALSE 0
#define NONE (-1)
#define UNSIGNED_SHORT_MAX 65535
#define FLAG(n) (1UL << (n))
#define TEST_FLAG(v,n) (((v) & FLAG(n)) != 0)
#define MIN(a,b) ((a) < (b) ? (a) : (b))
#endif
""", encoding="utf-8")
    (d / "cache/physical_memory_map.h").write_text("#define TAG_CACHE_SIZE 0x01600000\n", encoding="utf-8")
    (d / "tag_files/tag_groups.h").write_text("""
#ifndef TEST_TAG_GROUPS_H
#define TEST_TAG_GROUPS_H
#include "cseries.h"
struct tag_block { long count; void *address; void *definition; };
struct tag_data { long size; unsigned long pad; long file_offset; void *address; void *definition; };
struct tag_reference { unsigned long group_tag; char *name; long name_length; long index; };
#endif
""", encoding="utf-8")
    (d / "errors.h").write_text("#define _error_silent 0\nvoid error(int lvl, const char *fmt, ...);\n", encoding="utf-8")
    (d / "mcc_tag_validate.h").write_text("""
#ifndef TEST_MCC_VAL_H
#define TEST_MCC_VAL_H
struct mcc_validation_dispatch { int dummy; };
#endif
""", encoding="utf-8")

    test_c = d / "test_lm_cap.c"
    test_c.write_text(r"""
#include "cseries.h"
#include "tag_schema.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#undef malloc
#undef free

void *val_malloc(size_t s) { return malloc(s ? s : 1); }
void val_free(void *p) { if (!p) abort(); free(p); }
void error(int lvl, const char *fmt, ...) { (void)lvl; (void)fmt; }

void tag_validate_report(char const *message) { (void)message; }

struct tag_schema_group const tag_schema_mcc_groups[] = { {0} };
struct tag_schema_group const tag_schema_custom_edition_groups[] = { {0} };

static struct tag_schema_field const lm_elem_fields[] = { TAG_SCHEMA_END };
static struct tag_schema_definition const lm_elem_def = { "structure_lightmap", 0x20, lm_elem_fields };
static struct tag_schema_definition const scnr_elem_def = { "scenario", 0x10, lm_elem_fields };

struct test_sbsp_body {
    struct tag_block lightmaps;
};
static struct tag_schema_field const sbsp_fields[] = {
    TAG_SCHEMA_BLOCK(struct test_sbsp_body, lightmaps, lm_elem_def, 128),
    TAG_SCHEMA_END
};
static struct tag_schema_definition const sbsp_def = { "structure_bsp", 64, sbsp_fields };

static struct tag_schema_group const test_groups[] = {
    { 'scnr', { -1L, -1L }, &scnr_elem_def },
    { 'sbsp', { -1L, -1L }, &sbsp_def },
    { 0 }
};

struct tag_schema_group const *const tag_schema_group_lists[] = {
    test_groups,
    NULL
};

struct test_tag_instance {
    unsigned long group_tag;
    unsigned long parent_group_tags[2];
    long tag_index;
    char *name;
    void *base_address;
    unsigned long unused[2];
};
struct test_tag_header {
    struct test_tag_instance *instances;
    long scenario_tag_index;
    unsigned long checksum;
    long tag_count;
    long vertex_buffer_count;
    byte *vertex_buffers;
    long index_buffer_count;
    byte *index_buffers;
    unsigned long signature;
};
struct test_bsp_header {
    void *base_address;
    long vertex_buffer_count;
    byte *vertex_buffers;
    long index_buffer_count;
    byte *index_buffers;
    unsigned long signature;
};

static long run_bsp_case(long input_lm_count, long ocem_max_lm) {
    /* 1 MiB fake tag cache */
    byte *tc = (byte *)calloc(1, 1024 * 1024);
    struct test_tag_header *hdr = (struct test_tag_header *)tc;
    struct test_tag_instance *inst = (struct test_tag_instance *)(tc + 0x100);
    byte *bsp_base = tc + 0x10000;
    struct test_bsp_header *bh = (struct test_bsp_header *)bsp_base;
    struct test_sbsp_body *body = (struct test_sbsp_body *)(bsp_base + 0x100);
    byte *lm_data = bsp_base + 0x200;
    long ok;

    inst[0].group_tag = 'scnr';
    inst[0].parent_group_tags[0] = (unsigned long)-1L;
    inst[0].parent_group_tags[1] = (unsigned long)-1L;
    inst[0].tag_index = 0xE1000000L;
    inst[0].name = (char *)(tc + 0x200);
    inst[0].base_address = tc + 0x300;
    strcpy(inst[0].name, "levels\\test\\test");

    inst[1].group_tag = 'sbsp';
    inst[1].parent_group_tags[0] = (unsigned long)-1L;
    inst[1].parent_group_tags[1] = (unsigned long)-1L;
    inst[1].tag_index = 0xE1010001L;
    inst[1].name = (char *)(tc + 0x240);
    strcpy(inst[1].name, "levels\\test\\bsp0");

    hdr->instances = inst;
    hdr->scenario_tag_index = 0xE1000000L;
    hdr->tag_count = 2;
    hdr->signature = 'tags';

    bh->base_address = body;
    bh->signature = 'sbsp';
    body->lightmaps.count = input_lm_count;
    body->lightmaps.address = lm_data;

    if (!tag_validate_tags(hdr, 0x1000, 1024 * 1024, "test_lm"))
        return -10;

    tag_validate_set_ocem_max_lightmaps(ocem_max_lm);
    ok = tag_validate_structure_bsp(inst[1].tag_index, bsp_base, 0x40000);
    tag_validate_set_ocem_max_lightmaps(0);
    if (!ok) { free(tc); return -20; }
    ok = body->lightmaps.count;
    free(tc);
    return ok;
}

int main(void) {
    /* Vanilla/CE (ocem_max_lm = 0): 300 clamped to 128 */
    if (run_bsp_case(300, 0) != 128) return 1;
    /* Universal OCEM (ocem_max_lm = 256): 250 preserved, 300 clamped to 256 */
    if (run_bsp_case(250, 256) != 250) return 2;
    if (run_bsp_case(300, 256) != 256) return 3;
    /* PC UNLIMITED OCEMU (ocem_max_lm = 512): 300 & 500 preserved, 600 clamped to 512 */
    if (run_bsp_case(300, 512) != 300) return 4;
    if (run_bsp_case(500, 512) != 500) return 5;
    if (run_bsp_case(600, 512) != 512) return 6;
    printf("LIGHTMAP_CAPS_OK\n");
    return 0;
}
""", encoding="utf-8")
    exe = d / ("lm_val.exe" if sys.platform == "win32" else "lm_val")
    ld_flags = ["-fuse-ld=lld"] if sys.platform == "win32" else []
    cmd = [
        clang, *target_flags, *ld_flags, "-std=gnu89", "-O1", "-w",
        "-Wno-multichar",
        f"-I{d}", f"-I{GAME}",
        str(test_c), str(GAME / "tag_validate.c"),
        "-o", str(exe),
    ]
    r = subprocess.run(cmd, cwd=str(ROOT), capture_output=True, text=True)
    if r.returncode != 0:
        pytest.fail(f"Failed compiling lightmap validation harness:\n{r.stdout}\n{r.stderr}")
    return exe


@pytest.fixture(scope="module")
def mesh_harnesses(tmp_path_factory):
    base = tmp_path_factory.mktemp("ocem-mesh")
    return {
        0: _build_mesh_harness(base / "p0", 0),
        1: _build_mesh_harness(base / "p1", 1),
        "lm_val": _build_lightmap_validate_harness(base),
    }


def _pack_synthetic_stripped_ocem(out_path: Path, min_profile: int = 0, lightmap_count: int = 250):
    try:
        import zstandard as zstd
    except ImportError:
        zstd = None

    # Build a stripped sbsp chunk with lightmap_count lightmaps (1 empty material per lightmap)
    # and OCEM_FLAG_STRIPPED_BSP set, reusing the minimal tag layout from cache_file_formats tests.
    tag_base = 0x40440000
    scnr_idx = 0xE1000000
    sbsp_idx = 0xE1010001
    # Tag instances (2 x 32B) + names + scnr (0x5B0) + sbsp ref (0x20)
    tag_hdr_off = 0
    inst_off = 0x28
    names_off = 0x68
    scnr_name_off = names_off
    sbsp_name_off = names_off + 32
    scnr_off = 0x100
    sbsp_ref_off = scnr_off + 0x5B0
    tag_meta_size = sbsp_ref_off + 0x20

    # BSP virtual payload
    bsp_vaddr = tag_base + 0x20000
    bsp_hdr_off = 0
    bsp_body_off = 0x18
    # Structure BSP header: base_address at 0x00, signature 'sbsp' at 0x14
    # Structure BSP size: 0x288
    # lightmaps block at +0x104 (count = lightmap_count, addr)
    # collision_bsp block at +0x1C (0.. - wait: let's keep collision_bsp count = 0 for cache_file_formats? Let's check!)
    lm_array_off = bsp_body_off + 0x288
    mat_array_off = lm_array_off + lightmap_count * 0x20
    bsp_size = mat_array_off + 0x100 # 1 shared material (0x100 bytes) with 0 vertices

    bsp_buf = bytearray(bsp_size)
    struct.pack_into("<I4I I", bsp_buf, bsp_hdr_off,
        bsp_vaddr + bsp_body_off, 0, 0, 0, 0, 0x73627370)  # 'sbsp'
    # lightmaps block at structure_bsp + 0x104
    struct.pack_into("<II", bsp_buf, bsp_body_off + 0x104, lightmap_count, bsp_vaddr + lm_array_off)
    for lmi in range(lightmap_count):
        lm_o = lm_array_off + lmi * 0x20
        struct.pack_into("<hH", bsp_buf, lm_o + 0x00, -1, 0)  # bitmap_index = -1 (none)
        struct.pack_into("<II", bsp_buf, lm_o + 0x14, 1, bsp_vaddr + mat_array_off)  # 1 material (0 verts)
    # material (0x100 bytes): shader (-1 at +0x0C), vertex_type=0 (+0xB4), vertex_count=0 (+0xB8), uncompressed_vertices=0 (+0xD8)
    struct.pack_into("<I", bsp_buf, mat_array_off + 0x0C, 0xFFFFFFFF)
    struct.pack_into("<h", bsp_buf, mat_array_off + 0xB4, 0)

    tag_buf = bytearray(tag_meta_size)
    struct.pack_into("<I I I I 5I I", tag_buf, tag_hdr_off,
        tag_base + inst_off, scnr_idx, 0, 2, 0, 0, 0, 0, 0, 0x74616773)  # 'tags'
    # scnr instance
    struct.pack_into("<III I I I II", tag_buf, inst_off,
        0x73636E72, 0xFFFFFFFF, 0xFFFFFFFF, scnr_idx, tag_base + scnr_name_off, tag_base + scnr_off, 0, 0)
    tag_buf[scnr_name_off:scnr_name_off+16] = b"levels\\test\\map\x00"
    # sbsp instance (base_address MUST be 0 until loaded!)
    struct.pack_into("<III I I I II", tag_buf, inst_off + 0x20,
        0x73627370, 0xFFFFFFFF, 0xFFFFFFFF, sbsp_idx, tag_base + sbsp_name_off, 0, 0, 0)
    tag_buf[sbsp_name_off:sbsp_name_off+17] = b"levels\\test\\bsp0\x00"

    # scenario.structure_bsps block at scnr + 0x5A4: count=1, addr=tag_base+sbsp_ref_off
    struct.pack_into("<II", tag_buf, scnr_off + 0x5A4, 1, tag_base + sbsp_ref_off)
    # scenario_structure_bsp_reference (0x20 bytes):
    # +0x00 file_offset (virtual OCEM BSP base 0x78000000), +0x04 size, +0x08 addr, +0x10 group='sbsp', +0x1C tag_handle
    struct.pack_into("<IIII I I I I", tag_buf, sbsp_ref_off,
        0x78000000, bsp_size, bsp_vaddr, 0, 0x73627370, 0, 0, sbsp_idx)

    # Compress with Zstd if available, else store RAW (ocem_container_read_chunk supports both!)
    if zstd is not None:
        cctx = zstd.ZstdCompressor(level=3)
        tag_payload = cctx.compress(bytes(tag_buf))
        bsp_payload = cctx.compress(bytes(bsp_buf))
        flags = 0x0001 | (1 << 9)  # ZSTD_CHUNKS | STRIPPED_BSP
        codec = 1
    else:
        tag_payload = bytes(tag_buf)
        bsp_payload = bytes(bsp_buf)
        flags = 0x0001 | (1 << 9)  # virtual header span (raw codec=0 per chunk) | STRIPPED_BSP
        codec = 0

    body_off = 0x800
    chunk0_off = body_off
    chunk1_off = (chunk0_off + len(tag_payload) + 15) & ~15
    toc_off = (chunk1_off + len(bsp_payload) + 15) & ~15
    toc_bytes = 2 * 48
    total_bytes = toc_off + toc_bytes
    virtual_tag_off = (total_bytes + 0x7FF) & ~0x7FF

    hdr = bytearray(0x800)
    struct.pack_into("<IIIIII", hdr, 0x000, 0x68656164, 0x4F430261, virtual_tag_off + len(tag_buf), 0, virtual_tag_off, len(tag_buf))
    hdr[0x020:0x025] = b"test\x00"
    hdr[0x040:0x04E] = b"01.00.00.0609\x00"
    struct.pack_into("<h", hdr, 0x060, 1)  # mp
    struct.pack_into("<IHHIIQQQI III", hdr, 0x070,
        0x4D45434F, 2, min_profile, flags, 2, toc_off, toc_bytes, total_bytes, len(tag_buf), 1, 0, 0)
    crc = 0
    import zlib
    crc = zlib.crc32(hdr[0x070:0x0C8]) & 0xFFFFFFFF
    struct.pack_into("<I", hdr, 0x0C8, crc)
    struct.pack_into("<I", hdr, 0x7FC, 0x666F6F74)

    toc = bytearray(toc_bytes)
    struct.pack_into("<II QQQQ HHI", toc, 0, 1, 0, chunk0_off, len(tag_payload), len(tag_buf), 0, codec, 0, 0)
    struct.pack_into("<II QQQQ HHI", toc, 48, 2, 0, chunk1_off, len(bsp_payload), len(bsp_buf), 0, codec, 0, 0)

    out = bytearray(total_bytes)
    out[0:0x800] = hdr
    out[chunk0_off:chunk0_off+len(tag_payload)] = tag_payload
    out[chunk1_off:chunk1_off+len(bsp_payload)] = bsp_payload
    out[toc_off:toc_off+toc_bytes] = toc
    out_path.write_bytes(bytes(out))


def test_mesh_codecs_and_roundtrip(mesh_harnesses):
    for profile in (0, 1):
        r = subprocess.run([str(mesh_harnesses[profile]), "codecs"], capture_output=True, text=True)
        assert r.returncode == 0, f"codecs failed (p={profile}):\n{r.stdout}\n{r.stderr}"
        assert "CODECS_OK" in r.stdout


def test_mesh_profile_ceilings(mesh_harnesses):
    for profile in (0, 1):
        r = subprocess.run([str(mesh_harnesses[profile]), "caps"], capture_output=True, text=True)
        assert r.returncode == 0, f"caps failed (p={profile}):\n{r.stdout}\n{r.stderr}"
        assert f"CAPS_OK profile={profile}" in r.stdout


def test_real_odst_ce_ocemu_omsh(mesh_harnesses):
    if ODST_OCEMU is None or not ODST_OCEMU.is_file():
        pytest.skip(
            "External .ocemu sample not available "
            f"(set OPENFORGE_TEST_OCEMU to a valid .ocemu file; got: {ODST_OCEMU})"
        )
    # Profile 0 (Universal) must refuse PC UNLIMITED .ocemu
    r0 = subprocess.run([str(mesh_harnesses[0]), "inspect-omsh", str(ODST_OCEMU)], capture_output=True, text=True)
    assert r0.returncode == 2
    assert "OPEN_FAIL" in r0.stdout

    # Profile 1 (PC UNLIMITED) must unpack all 403,674 LOD0 triangles cleanly
    r1 = subprocess.run([str(mesh_harnesses[1]), "inspect-omsh", str(ODST_OCEMU)], capture_output=True, text=True)
    assert r1.returncode == 0, f"OMSH unpack failed:\n{r1.stdout}\n{r1.stderr}"
    assert "OMSH_OK" in r1.stdout
    assert "tris_lod0=403674" in r1.stdout


def test_stripped_bsp_loads_over_250_lightmaps(mesh_harnesses, tmp_path):
    ocem_path = tmp_path / "stripped_250lm.ocem"
    _pack_synthetic_stripped_ocem(ocem_path, min_profile=0, lightmap_count=250)
    for profile in (0, 1):
        r = subprocess.run([str(mesh_harnesses[profile]), "load-stripped", str(ocem_path)], capture_output=True, text=True)
        assert r.returncode == 0, f"stripped BSP load failed (p={profile}):\n{r.stdout}\n{r.stderr}"
        assert "STRIPPED_LOAD=0 bsp_count=1" in r.stdout


def test_lightmap_validation_limits_gated(mesh_harnesses):
    r = subprocess.run([str(mesh_harnesses["lm_val"])], capture_output=True, text=True)
    assert r.returncode == 0, f"lightmap validation cap test failed:\n{r.stdout}\n{r.stderr}"
    assert "LIGHTMAP_CAPS_OK" in r.stdout
