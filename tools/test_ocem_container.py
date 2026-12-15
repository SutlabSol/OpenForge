"""Tests for OCEM v1/v2 containers, profile gates, CRC/BLAKE2b integrity, and Chimera Zstd probe."""
import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import zlib

import pytest

ROOT = Path(__file__).resolve().parents[1]
GAME = ROOT / "port/linux/game"
SRC = ROOT / "port/linux/src"
THIRD = ROOT / "port/third_party"

_SAMPLE_OCEMU_ENV = os.environ.get("OPENFORGE_TEST_OCEMU", "").strip()
SAMPLE_OCEMU = Path(_SAMPLE_OCEMU_ENV) if _SAMPLE_OCEMU_ENV else None

HARNESS_C = r"""
#define OCEM_STANDALONE_TEST 1
#include "cache_file_formats.h"
#include "ocem_cache.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

/* Stubs for config_* and opus_* when linking ocem_codecs.c standalone */
int config_boolean(char const *name)
{
    if (!name) return 0;
    if (!strcmp(name, "ocem.enabled")) return 1;
    if (!strcmp(name, "ocem.bvh_collision")) return 1;
    if (!strcmp(name, "ocem.gpu_mesh")) return 1;
    return 0;
}
double config_real(char const *name)
{
    (void)name;
    return 0.0;
}
long config_integer(char const *name)
{
    if (name && !strcmp(name, "ocem.max_texture_size")) return 4096L;
    return 0L;
}

typedef struct OpusDecoder OpusDecoder;
OpusDecoder *opus_decoder_create(int fs, int channels, int *error)
{
    (void)fs; (void)channels;
    if (error) *error = -1;
    return NULL;
}
int opus_decode(OpusDecoder *st, const unsigned char *data, int len, short *pcm, int frame_size, int decode_fec)
{
    (void)st; (void)data; (void)len; (void)pcm; (void)frame_size; (void)decode_fec;
    return -1;
}
void opus_decoder_destroy(OpusDecoder *st)
{
    (void)st;
}

struct test_ocem_source
{
    FILE *fp;
    uint64_t file_size;
    uint8_t *tag_meta;
    uint32_t tag_meta_offset;
    uint32_t tag_meta_size;
};

static int test_read(void *ctx, uint64_t offset, uint32_t size, void *buffer)
{
    struct test_ocem_source *s = (struct test_ocem_source *)ctx;
    if (size == 0)
        return 1;
    if (s->tag_meta && s->tag_meta_size > 0 &&
        offset >= (uint64_t)s->tag_meta_offset &&
        (uint64_t)size <= (uint64_t)s->tag_meta_size &&
        offset - (uint64_t)s->tag_meta_offset <= (uint64_t)s->tag_meta_size - (uint64_t)size)
    {
        memcpy(buffer, s->tag_meta + (size_t)(offset - (uint64_t)s->tag_meta_offset), size);
        return 1;
    }
#ifdef _WIN32
    if (_fseeki64(s->fp, (int64_t)offset, SEEK_SET) != 0)
        return 0;
#else
    if (fseeko(s->fp, (off_t)offset, SEEK_SET) != 0)
        return 0;
#endif
    return fread(buffer, 1, size, s->fp) == size;
}

static uint8_t *alloc_tag_window(size_t bytes, int *used_valloc)
{
#ifdef _WIN32
    uint8_t *p = (uint8_t *)VirtualAlloc(NULL, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (p)
    {
        *used_valloc = 1;
        return p;
    }
#endif
    *used_valloc = 0;
    return (uint8_t *)calloc(bytes, 1);
}

static void free_tag_window(uint8_t *p, int used_valloc)
{
    if (!p) return;
#ifdef _WIN32
    if (used_valloc)
    {
        VirtualFree(p, 0, MEM_RELEASE);
        return;
    }
#endif
    (void)used_valloc;
    free(p);
}

int main(int argc, char **argv)
{
    char const *mode;
    char const *path;
    FILE *fp;
    uint8_t hdr[CACHE_FILE_HEADER_BYTES];
    uint64_t fsize;

    if (argc < 3)
        return 2;
    mode = argv[1];
    path = argv[2];

    fp = fopen(path, "rb");
    if (!fp)
        return 3;
#ifdef _WIN32
    {
        int64_t endp;
        if (_fseeki64(fp, 0, SEEK_END) != 0 || (endp = _ftelli64(fp)) < 0 || _fseeki64(fp, 0, SEEK_SET) != 0)
        {
            fclose(fp);
            return 4;
        }
        fsize = (uint64_t)endp;
    }
#else
    {
        off_t endp;
        if (fseeko(fp, 0, SEEK_END) != 0 || (endp = ftello(fp)) < 0 || fseeko(fp, 0, SEEK_SET) != 0)
        {
            fclose(fp);
            return 4;
        }
        fsize = (uint64_t)endp;
    }
#endif
    if (fsize < CACHE_FILE_HEADER_BYTES || fread(hdr, 1, CACHE_FILE_HEADER_BYTES, fp) != CACHE_FILE_HEADER_BYTES)
    {
        fclose(fp);
        return 5;
    }

    if (!strcmp(mode, "probe"))
    {
        struct ocem_sub_header sub;
        int is_chimera = 0;
        int probe = ocem_probe_header(hdr, fsize, &sub, &is_chimera);
        struct test_ocem_source ts;
        struct cache_file_source src;
        struct cache_file_identity id;
        enum cache_file_status id_status;

        memset(&ts, 0, sizeof(ts));
        ts.fp = fp;
        ts.file_size = fsize;
        src.context = &ts;
        src.read = test_read;
        src.size = fsize;
        id_status = cache_file_identify(&src, &id);
        printf("probe=%d chimera=%d min_profile=%u flags=0x%x toc=%u identify=%d fmt=%d id_profile=%u id_flags=0x%x\n",
            probe, is_chimera, (unsigned)sub.min_profile, (unsigned)sub.feature_flags,
            (unsigned)sub.toc_entry_count, (int)id_status, (int)id.format,
            (unsigned)id.ocem_min_profile, (unsigned)id.ocem_feature_flags);
        fclose(fp);
        return 0;
    }

    if (!strcmp(mode, "load"))
    {
        struct ocem_container cont;
        struct ocem_chunk_descriptor const *tag_desc;
        uint8_t *tag_buf = NULL;
        uint32_t tag_bytes = 0;
        uint32_t tag_sig = 0;
        struct test_ocem_source ts;
        struct cache_file_source src;
        struct test_ocem_source res_ts[NUMBER_OF_RESOURCE_MAP_TYPES];
        struct resource_map res_storage[NUMBER_OF_RESOURCE_MAP_TYPES];
        struct resource_map *res[NUMBER_OF_RESOURCE_MAP_TYPES];
        struct custom_edition_load_report rep;
        uint32_t cap = OCEM_TAG_CACHE_BYTES;
        int valloc = 0;
        uint8_t *tag_cache;
        enum cache_file_status st;
        char dir[512];
        const char *slash;
        const char *bslash;
        const char *sep;
        int t;

        fclose(fp);
        if (!ocem_container_open(path, &cont))
        {
            printf("open=0\n");
            return 0;
        }
        tag_desc = ocem_container_find_chunk(&cont, OCEM_CHUNK_TAG_META, 0);
        if (!tag_desc || !ocem_container_read_chunk(&cont, tag_desc, &tag_buf, &tag_bytes))
        {
            printf("open=1 read_tag_meta=0\n");
            ocem_container_close(&cont);
            return 0;
        }
        if (tag_bytes >= 0x28U)
        {
            tag_sig = (uint32_t)tag_buf[0x24] | ((uint32_t)tag_buf[0x25] << 8) |
                      ((uint32_t)tag_buf[0x26] << 16) | ((uint32_t)tag_buf[0x27] << 24);
        }
        memset(&ts, 0, sizeof(ts));
        ts.fp = fopen(path, "rb");
        ts.file_size = cont.file_size;
        ts.tag_meta = tag_buf;
        ts.tag_meta_offset = ocem_le32(hdr + 0x10U);
        ts.tag_meta_size = tag_bytes;
        src.context = &ts;
        src.read = test_read;
        src.size = cont.file_size;
        memset(res_ts, 0, sizeof(res_ts));
        memset(res_storage, 0, sizeof(res_storage));
        memset(res, 0, sizeof(res));
        slash = strrchr(path, '/');
        bslash = strrchr(path, '\\');
        sep = slash > bslash ? slash : bslash;
        if (sep && (size_t)(sep - path + 1) < sizeof(dir))
        {
            size_t dlen = (size_t)(sep - path + 1);
            memcpy(dir, path, dlen);
            dir[dlen] = 0;
        }
        else
        {
            dir[0] = 0;
        }
        for (t = _resource_map_bitmaps; t < NUMBER_OF_RESOURCE_MAP_TYPES; t++)
        {
            char rpath[600];
            FILE *rfp;
            snprintf(rpath, sizeof(rpath), "%s%s.map", dir, resource_map_type_describe((enum resource_map_type)t));
            rfp = fopen(rpath, "rb");
            if (rfp)
            {
#ifdef _WIN32
                int64_t rend;
                if (_fseeki64(rfp, 0, SEEK_END) == 0 && (rend = _ftelli64(rfp)) >= 0 && _fseeki64(rfp, 0, SEEK_SET) == 0)
#else
                off_t rend;
                if (fseeko(rfp, 0, SEEK_END) == 0 && (rend = ftello(rfp)) >= 0 && fseeko(rfp, 0, SEEK_SET) == 0)
#endif
                {
                    struct cache_file_source rsrc;
                    res_ts[t].fp = rfp;
                    res_ts[t].file_size = (uint64_t)rend;
                    rsrc.context = &res_ts[t];
                    rsrc.read = test_read;
                    rsrc.size = (uint64_t)rend;
                    if (resource_map_open(&rsrc, (enum resource_map_type)t, &res_storage[t]) == _cache_file_status_ok)
                    {
                        res[t] = &res_storage[t];
                        /* resource_map keeps pointer to source; store source safely */
                        res[t]->source = malloc(sizeof(rsrc));
                        memcpy((void *)res[t]->source, &rsrc, sizeof(rsrc));
                    }
                }
                if (!res[t]) fclose(rfp);
            }
        }
        if (!cont.sub.min_profile)
            cap = (uint32_t)OCEM_UNIVERSAL_TAG_CACHE_BYTES;
        tag_cache = alloc_tag_window((size_t)cap, &valloc);
        st = tag_cache ? custom_edition_cache_load(&src, res, tag_cache, cap, &rep) : _cache_file_status_out_of_memory;
        printf("open=1 read_tag_meta=1 tag_bytes=%u tag_sig=0x%08x toc=%u load=%d problem_tag=%d problem_loc=0x%08x tags=%d bsps=%d\n",
            (unsigned)tag_bytes, (unsigned)tag_sig, (unsigned)cont.sub.toc_entry_count,
            (int)st, (int)rep.problem_tag_index, (unsigned)rep.problem_location, (int)rep.tag_count, (int)rep.structure_bsp_count);
        for (t = _resource_map_bitmaps; t < NUMBER_OF_RESOURCE_MAP_TYPES; t++)
        {
            if (res[t])
            {
                void *sp = (void *)res[t]->source;
                resource_map_close(res[t]);
                free(sp);
            }
            if (res_ts[t].fp) fclose(res_ts[t].fp);
        }
        free_tag_window(tag_cache, valloc);
        if (ts.fp) fclose(ts.fp);
        ocem_free(tag_buf);
        ocem_container_close(&cont);
        return 0;
    }

    if (!strcmp(mode, "verify_all"))
    {
        struct ocem_container cont;
        struct ocem_chunk_descriptor const *tag_desc;
        uint8_t *tag_buf = NULL;
        uint32_t tag_bytes = 0;
        uint32_t chunks_ok = 0, omsh_ok = 0, obvh_ok = 0, otex_ok = 0;
        uint32_t i;
        struct test_ocem_source ts;
        struct cache_file_source src;
        struct cache_file_source dummy_bm_src, dummy_sn_src;
        struct resource_map dummy_bm, dummy_sn;
        struct resource_map *res[NUMBER_OF_RESOURCE_MAP_TYPES];
        struct custom_edition_load_report rep;
        uint32_t cap = OCEM_TAG_CACHE_BYTES;
        int valloc = 0;
        uint8_t *tag_cache;
        enum cache_file_status st;

        fclose(fp);
        if (!ocem_container_open(path, &cont))
        {
            printf("open=0\n");
            return 0;
        }
        for (i = 0; i < cont.sub.toc_entry_count; i++)
        {
            uint8_t *cbuf = NULL;
            uint32_t cbytes = 0;
            struct ocem_chunk_descriptor const *d = &cont.toc[i];
            if (!ocem_container_read_chunk(&cont, d, &cbuf, &cbytes) || !cbuf)
            {
                printf("open=1 chunk_fail=%u\n", (unsigned)i);
                ocem_container_close(&cont);
                return 0;
            }
            if (d->chunk_type == OCEM_CHUNK_TAG_META)
            {
                uint32_t sig = cbytes >= 0x28U ? ocem_le32(cbuf + 0x24U) : 0U;
                if (sig == 0x74616773UL)
                {
                    tag_buf = cbuf;
                    tag_bytes = cbytes;
                    cbuf = NULL;
                    chunks_ok++;
                }
            }
            else if (d->chunk_type == OCEM_CHUNK_BSP_GPU_MESH && cbytes >= OCEM_MESH_HEADER_BYTES && ocem_le32(cbuf) == OCEM_MESH_CHUNK_MAGIC)
            {
                omsh_ok++;
                chunks_ok++;
            }
            else if (d->chunk_type == OCEM_CHUNK_BSP_COLL_BVH && cbytes >= OCEM_BVH_HEADER_BYTES && ocem_le32(cbuf) == OCEM_BVH_MAGIC)
            {
                obvh_ok++;
                chunks_ok++;
            }
            else if (d->chunk_type == OCEM_CHUNK_TEXTURE_PAGE && cbytes >= 20U && ocem_le32(cbuf) == 0x5845544FUL)
            {
                otex_ok++;
                chunks_ok++;
            }
            else
            {
                chunks_ok++;
            }
            ocem_free(cbuf);
        }
        tag_desc = ocem_container_find_chunk(&cont, OCEM_CHUNK_TAG_META, 0);
        if (!tag_desc || !tag_buf)
        {
            printf("open=1 tag_meta=0\n");
            ocem_container_close(&cont);
            return 0;
        }
        memset(&ts, 0, sizeof(ts));
        ts.fp = fopen(path, "rb");
        ts.file_size = cont.file_size;
        ts.tag_meta = tag_buf;
        ts.tag_meta_offset = ocem_le32(hdr + 0x10U);
        ts.tag_meta_size = tag_bytes;
        src.context = &ts;
        src.read = test_read;
        src.size = cont.file_size;
        memset(&dummy_bm_src, 0, sizeof(dummy_bm_src));
        memset(&dummy_sn_src, 0, sizeof(dummy_sn_src));
        dummy_bm_src.size = 0x10000000ULL;
        dummy_sn_src.size = 0x10000000ULL;
        memset(&dummy_bm, 0, sizeof(dummy_bm));
        memset(&dummy_sn, 0, sizeof(dummy_sn));
        dummy_bm.type = _resource_map_bitmaps;
        dummy_bm.source = &dummy_bm_src;
        dummy_sn.type = _resource_map_sounds;
        dummy_sn.source = &dummy_sn_src;
        memset(res, 0, sizeof(res));
        res[_resource_map_bitmaps] = &dummy_bm;
        res[_resource_map_sounds] = &dummy_sn;
        if (!cont.sub.min_profile)
            cap = (uint32_t)OCEM_UNIVERSAL_TAG_CACHE_BYTES;
        tag_cache = alloc_tag_window((size_t)cap, &valloc);
        st = tag_cache ? custom_edition_cache_load(&src, res, tag_cache, cap, &rep) : _cache_file_status_out_of_memory;
        printf("open=1 chunks_ok=%u omsh_ok=%u obvh_ok=%u otex_ok=%u load=%d tags=%d bsps=%d\n",
            (unsigned)chunks_ok, (unsigned)omsh_ok, (unsigned)obvh_ok, (unsigned)otex_ok,
            (int)st, (int)rep.tag_count, (int)rep.structure_bsp_count);
        free_tag_window(tag_cache, valloc);
        if (ts.fp) fclose(ts.fp);
        ocem_free(tag_buf);
        ocem_container_close(&cont);
        return 0;
    }

    fclose(fp);
    return 6;
}
"""


def find_clang():
    for candidate in (shutil.which("clang"), r"C:\Program Files\LLVM\bin\clang.exe"):
        if candidate and Path(candidate).is_file():
            return candidate
    return None


def compile_harness(tmp_dir: Path, profile: int) -> Path:
    clang = find_clang()
    if clang is None:
        pytest.skip("clang is needed to build OCEM test harness")
    harness_src = tmp_dir / f"test_ocem_harness_p{profile}.c"
    harness_src.write_text(HARNESS_C, encoding="utf-8")
    exe = tmp_dir / (f"ocem_harness_p{profile}.exe" if sys.platform == "win32" else f"ocem_harness_p{profile}")

    target_flags = ["--target=i686-pc-windows-msvc", "-D_CRT_SECURE_NO_WARNINGS"] if sys.platform == "win32" else ["-m32"]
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

    sources = [
        str(harness_src),
        str(GAME / "cache_file_formats.c"),
        str(GAME / "ocem_cache.c"),
        str(GAME / "ocem_mesh.c"),
        str(GAME / "ocem_model.c"),
        str(GAME / "ocem_tag_ext.c"),
        str(SRC / "ocem_codecs.c"),
        str(SRC / "ocem_zstd.c"),
        str(THIRD / "monocypher/monocypher.c"),
        *zlib_objs,
    ]
    ld_flags = ["-fuse-ld=lld"] if sys.platform == "win32" else []
    cmd = [
        clang,
        *target_flags,
        *ld_flags,
        "-O1",
        "-w",
        f"-DOCEM_BUILD_PROFILE={profile}",
        "-DOCEM_STANDALONE_TEST=1",
        "-DZ_PREFIX",
        "-Dz_errmsg=z_port_errmsg",
        f"-I{inc_dir}",
        f"-I{GAME}",
        f"-I{SRC}",
        f"-I{THIRD / 'zlib'}",
        f"-I{THIRD / 'monocypher'}",
        f"-I{THIRD / 'zstd/lib'}",
        f"-I{THIRD / 'zstd/lib/common'}",
        *sources,
        "-o",
        str(exe),
    ]
    res = subprocess.run(cmd, cwd=str(ROOT), capture_output=True, text=True)
    if res.returncode != 0:
        pytest.fail(f"Failed building profile {profile} harness:\n{res.stdout}\n{res.stderr}")
    return exe


@pytest.fixture(scope="module")
def harnesses(tmp_path_factory):
    d = tmp_path_factory.mktemp("ocem-harness")
    return {
        0: compile_harness(d, 0),
        1: compile_harness(d, 1),
    }


def run_harness(exe: Path, mode: str, path: Path) -> dict[str, str]:
    res = subprocess.run([str(exe), mode, str(path)], capture_output=True, text=True)
    assert res.returncode == 0, (res.returncode, res.stdout, res.stderr)
    out = {}
    for tok in res.stdout.strip().split():
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def build_synthetic_ocem(
    min_profile: int = 0,
    feature_flags: int = 0x01,
    corrupt_crc: bool = False,
    corrupt_chunk_hash: bool = False,
) -> bytes:
    """Builds a minimal valid OCEM v2 container with 1 raw TAG_META chunk."""
    tag_bytes = bytearray(0x28 + 0x20 + 0x5B0 + 0x10)
    # Minimal 1-tag scenario TAG_META at virtual 0x40440000
    struct.pack_into("<I", tag_bytes, 0x00, 0x40440028)  # instances VA
    struct.pack_into("<I", tag_bytes, 0x04, 0xE1740000)  # scenario handle
    struct.pack_into("<I", tag_bytes, 0x0C, 1)           # tag_count = 1
    struct.pack_into("<II", tag_bytes, 0x14, 0x800, 0)   # model_data off/idx_off
    struct.pack_into("<I", tag_bytes, 0x20, 0)           # model_data_size
    struct.pack_into("<I", tag_bytes, 0x24, 0x74616773)  # 'tags'

    # Instance 0 ('scnr')
    struct.pack_into("<IiiiII", tag_bytes, 0x28,
                     0x73636E72, -1, -1, 0xE1740000 & 0xFFFFFFFF - 0xFFFFFFFF if False else 0,
                     0x40440028 + 0x20 + 0x5B0, 0x40440028 + 0x20)
    # Fix instance 0 properly (group='scnr', handle=0xE1740000, name=0x404405F8, addr=0x40440048)
    struct.pack_into("<IiiiIII", tag_bytes, 0x28,
                     0x73636E72, -1, -1, -0x1E8C0000, 0x40440028 + 0x20 + 0x5B0, 0x40440028 + 0x20, 0)
    tag_bytes[0x28 + 0x20 + 0x5B0:0x28 + 0x20 + 0x5B5] = b"test\x00"

    chunk_off = 0x800
    toc_off = chunk_off + len(tag_bytes)
    total_bytes = toc_off + 48
    virt_tag_off = (total_bytes + 0x7FF) & ~0x7FF
    virt_file_len = virt_tag_off + len(tag_bytes)

    digest_64 = struct.unpack("<Q", hashlib.blake2b(tag_bytes, digest_size=32).digest()[:8])[0]
    if corrupt_chunk_hash:
        digest_64 ^= 0x123456789ABCDEF0

    toc = struct.pack(
        "<IIQQQQHHI",
        1,              # OCEM_CHUNK_TAG_META
        0,              # sub_id
        chunk_off,
        len(tag_bytes),
        len(tag_bytes),
        digest_64,
        0,              # codec = raw
        0,
        0,
    )

    sub = bytearray(144)
    struct.pack_into(
        "<IHHIIQQQIIII",
        sub,
        0,
        0x4D45434F,     # "OCEM"
        2,              # v2
        min_profile,
        feature_flags,
        1,              # toc_entry_count
        toc_off,
        48,
        total_bytes,
        0x01000000,
        0,
        0,
        0,
    )
    struct.pack_into("<I", sub, 0x54, 0)
    crc = zlib.crc32(sub[:0x58]) & 0xFFFFFFFF
    if corrupt_crc:
        crc ^= 0xDEADBEEF
    struct.pack_into("<I", sub, 0x58, crc)

    hdr = bytearray(0x800)
    struct.pack_into("<IIIIII", hdr, 0x00, 0x68656164, 0x4F430261, virt_file_len, 0, virt_tag_off, len(tag_bytes))
    hdr[0x20:0x25] = b"test\x00"
    hdr[0x40:0x4E] = b"01.00.00.0609\x00"
    struct.pack_into("<H", hdr, 0x60, 1)
    hdr[0x70:0x70 + 144] = sub
    struct.pack_into("<I", hdr, 0x7FC, 0x666F6F74)

    return bytes(hdr + tag_bytes + toc)


def test_universal_synthetic_ocem_loads_on_both_profiles(harnesses, tmp_path):
    p = tmp_path / "univ.ocem"
    p.write_bytes(build_synthetic_ocem(min_profile=0, feature_flags=0x01))
    for prof in (0, 1):
        res = run_harness(harnesses[prof], "load", p)
        assert res["open"] == "1"
        assert res["read_tag_meta"] == "1"
        assert res["tag_sig"] == "0x74616773"
        assert res["load"] == "0", res


def test_tag_ext_sim_rejected_on_universal(harnesses, tmp_path):
    p = tmp_path / "sim.ocem"
    p.write_bytes(build_synthetic_ocem(min_profile=0, feature_flags=0x1001))
    res0 = run_harness(harnesses[0], "probe", p)
    assert res0["probe"] == "-2"
    assert res0["identify"] != "0"
    res1 = run_harness(harnesses[1], "probe", p)
    assert res1["probe"] == "1"
    assert res1["identify"] == "0"


def test_corrupt_crc_and_blake2b_rejected(harnesses, tmp_path):
    bad_crc = tmp_path / "bad_crc.ocem"
    bad_crc.write_bytes(build_synthetic_ocem(corrupt_crc=True))
    res = run_harness(harnesses[1], "probe", bad_crc)
    assert res["probe"] == "-1"
    assert res["identify"] == "5"  # _cache_file_status_bad_signatures

    bad_hash = tmp_path / "bad_hash.ocem"
    bad_hash.write_bytes(build_synthetic_ocem(corrupt_chunk_hash=True))
    res2 = run_harness(harnesses[1], "load", bad_hash)
    assert res2["open"] == "1"
    assert res2["read_tag_meta"] == "0"


def test_chimera_zstd_detected_as_non_ocem_chimera(harnesses, tmp_path):
    hdr = bytearray(0x800)
    struct.pack_into("<II", hdr, 0x00, 0x68656164, 0x861A0261)
    struct.pack_into("<I", hdr, 0x7FC, 0x666F6F74)
    p = tmp_path / "chimera.map"
    p.write_bytes(bytes(hdr))
    res = run_harness(harnesses[1], "probe", p)
    assert res["probe"] == "0"
    assert res["chimera"] == "1"


def test_real_odst_ce_ocemu_sample(harnesses):
    if SAMPLE_OCEMU is None or not SAMPLE_OCEMU.is_file():
        pytest.skip(
            "External .ocemu sample not available "
            f"(set OPENFORGE_TEST_OCEMU to a valid .ocemu file; got: {SAMPLE_OCEMU})"
        )
    p0 = run_harness(harnesses[0], "probe", SAMPLE_OCEMU)
    assert p0["probe"] == "-2"
    assert p0["identify"] != "0"

    p1 = run_harness(harnesses[1], "probe", SAMPLE_OCEMU)
    assert p1["probe"] == "1"
    assert p1["chimera"] == "0"
    assert p1["min_profile"] == "1"
    assert p1["flags"] == "0xe7"
    assert p1["toc"] == "114"
    assert p1["identify"] == "0"

    l1 = run_harness(harnesses[1], "load", SAMPLE_OCEMU)
    assert l1["open"] == "1"
    assert l1["read_tag_meta"] == "1"
    assert l1["tag_bytes"] == "5873369"
    assert l1["tag_sig"] == "0x74616773"
    assert l1["toc"] == "114"
    # Stock 123 MB bitmaps.map fails range check safely (status 34 = _cache_file_status_bad_resource_data_range)
    assert l1["load"] == "34", l1

    v1 = run_harness(harnesses[1], "verify_all", SAMPLE_OCEMU)
    assert v1["open"] == "1"
    assert v1["chunks_ok"] == "114"
    assert v1["omsh_ok"] == "1"
    assert v1["obvh_ok"] == "1"
    assert v1["otex_ok"] == "111"
    assert v1["load"] == "0", v1
    assert v1["tags"] == "2617"
    assert v1["bsps"] == "1"
