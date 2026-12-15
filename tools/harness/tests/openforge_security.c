/*
OPENFORGE_SECURITY.C (test)

Regression tests for Turn #3 High-severity security fixes extracted from real sources:
- ocem_bvh_unpack (port/linux/game/ocem_bvh.c) — reject cyclic BVH nodes
- chimera_write_cb (port/linux/game/ocem_cache.c) — cap decompression & prevent u32 wrap
- ocem_bc_decode_surface (port/linux/src/ocem_codecs.c) — guard width/height wrap
- openforge_net_get_machine_perm (port/openforge/src/openforge_network.c) — fail closed
- firefight_stats_get_api_base_url (port/linux/game/faber_social_bridge.c) — HTTPS-only
*/

#include "harness.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define OCEM_BVH_MAGIC             0x4856424FUL
#define OCEM_BVH_HEADER_BYTES      44U
#define OCEM_BVH_NODE_BYTES        16U
#define OCEM_BVH_TRI_BYTES         16U
#define OCEM_MAX_BVH_NODES         8388608UL
#define OCEM_MAX_BVH_VERTICES      4194304UL
#define OCEM_MAX_BVH_TRIANGLES     4194304UL
#define OCEM_CACHE_FILE_MAX_BYTES  0x40000000ULL

#define FORGE_MAX_CLIENT_MACHINES  32
#define OF_PERM_FULL               0
#define OF_PERM_BUILD_MOVE         1
#define OF_PERM_VIEW_ONLY          2

static uint8_t s_machine_perm[FORGE_MAX_CLIENT_MACHINES];
static char const *s_mock_api_url = "";

static char const *config_string(char const *name)
{
	if (name && strcmp(name, "stats.api_url") == 0)
		return s_mock_api_url;
	return "";
}

static void bcdec_bc1(void const *src, void *dst, int pitch) { (void)src; (void)dst; (void)pitch; }
static void bcdec_bc2(void const *src, void *dst, int pitch) { (void)src; (void)dst; (void)pitch; }
static void bcdec_bc3(void const *src, void *dst, int pitch) { (void)src; (void)dst; (void)pitch; }
static void bcdec_bc4(void const *src, void *dst, int pitch) { (void)src; (void)dst; (void)pitch; }
static void bcdec_bc5(void const *src, void *dst, int pitch) { (void)src; (void)dst; (void)pitch; }
static void bcdec_bc7(void const *src, void *dst, int pitch) { (void)src; (void)dst; (void)pitch; }

static uint16_t ocem_le16(uint8_t const *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t ocem_le32(uint8_t const *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
		((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static float ocem_lef32(uint8_t const *p)
{
	union { uint32_t u; float f; } u;
	u.u = ocem_le32(p);
	return u.f;
}

static void ocem_w16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v & 0xFFU);
	p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void ocem_w32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xFFU);
	p[1] = (uint8_t)((v >> 8) & 0xFFU);
	p[2] = (uint8_t)((v >> 16) & 0xFFU);
	p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static void ocem_wf32(uint8_t *p, float v)
{
	union { float f; uint32_t u; } u;
	u.f = v;
	ocem_w32(p, u.u);
}

struct chimera_stream_ctx
{
	void *fh;
	uint64_t read_off;
	uint64_t read_end;
	uint8_t *out_buf;
	uint32_t out_used;
	uint32_t out_cap;
};

#include "defs.inc"
#include "under_test.inc"

static void build_test_bvh_payload(uint8_t *buf, uint32_t right_node_val)
{
	/* 3 verts, 3 nodes (root internal at 0, leaf left at 1, leaf right at 2), 2 tris */
	uint8_t *p;
	memset(buf, 0, 44 + 3 * 12 + 3 * 16 + 2 * 16);
	ocem_w32(buf + 0, OCEM_BVH_MAGIC);
	ocem_w32(buf + 4, 1U);
	ocem_wf32(buf + 8, -10.0f);
	ocem_wf32(buf + 12, -10.0f);
	ocem_wf32(buf + 16, -10.0f);
	ocem_wf32(buf + 20, 10.0f);
	ocem_wf32(buf + 24, 10.0f);
	ocem_wf32(buf + 28, 10.0f);
	ocem_w32(buf + 32, 3U);
	ocem_w32(buf + 36, 3U);
	ocem_w32(buf + 40, 2U);

	p = buf + 44 + 3 * 12;
	/* Node 0: internal -> left=1, right=right_node_val */
	ocem_w32(p + 12, right_node_val & 0x7FFFFFFFUL);
	p += 16;
	/* Node 1: leaf -> 1 tri at 0 */
	ocem_w32(p + 12, 0x81000000UL);
	p += 16;
	/* Node 2: leaf -> 1 tri at 1 */
	ocem_w32(p + 12, 0x81000001UL);
	p += 16;

	/* Tri 0 & Tri 1 */
	ocem_w32(p + 0, 0); ocem_w32(p + 4, 1); ocem_w32(p + 8, 2);
	p += 16;
	ocem_w32(p + 0, 0); ocem_w32(p + 4, 1); ocem_w32(p + 8, 2);
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";

	CASE("bvh_cycle")
	{
		uint8_t buf[44 + 3 * 12 + 3 * 16 + 2 * 16];
		struct ocem_bvh bvh;
		uint32_t raw_sz = (uint32_t)sizeof(buf);

		build_test_bvh_payload(buf, 2U);
		CHECK(ocem_bvh_unpack(buf, raw_sz, &bvh) == 1, "valid preorder BVH2 should unpack");
		ocem_bvh_dispose(&bvh);

		build_test_bvh_payload(buf, 0U);
		CHECK(ocem_bvh_unpack(buf, raw_sz, &bvh) == 0, "self-loop right=0 must be rejected");

		build_test_bvh_payload(buf, 1U);
		CHECK(ocem_bvh_unpack(buf, raw_sz, &bvh) == 0, "left-child alias right=1 must be rejected");
	}
	else CASE("chimera_bomb")
	{
		struct chimera_stream_ctx ctx;
		uint8_t dummy[16];
		memset(&ctx, 0, sizeof(ctx));
		memset(dummy, 0x41, sizeof(dummy));
		ctx.out_cap = 64U;
		ctx.out_buf = (uint8_t *)malloc(ctx.out_cap);
		ctx.out_used = 0x3FFFFFF8U;

		CHECK(chimera_write_cb(&ctx, dummy, 16UL) == 0,
			"chimera_write_cb must reject write exceeding max_bytes");
		CHECK(chimera_write_cb(&ctx, dummy, 0xFFFFFF00UL) == 0,
			"chimera_write_cb must reject integer-wrapping length");
		free(ctx.out_buf);
	}
	else CASE("bc_dims")
	{
		uint8_t src[64];
		uint8_t dst[64];
		memset(src, 0, sizeof(src));
		CHECK(ocem_bc_decode_surface(_ocem_bc_format_bc1, 0xFFFFFFFDu, 4u, src, sizeof(src), dst, 0) == 0,
			"wrapping width 0xFFFFFFFD must be rejected");
		CHECK(ocem_bc_decode_surface(_ocem_bc_format_rgba, 32768u, 32768u, src, sizeof(src), dst, 0) == 0,
			"oversized 32768x32768 surface must be rejected");
		CHECK(ocem_bc_decode_surface(_ocem_bc_format_rgba, 2u, 2u, src, 16u, dst, 0) == 1,
			"valid 2x2 RGBA decode must succeed");
	}
	else CASE("net_perm_fail_closed")
	{
		memset(s_machine_perm, OF_PERM_FULL, sizeof(s_machine_perm));
		CHECK(openforge_net_get_machine_perm(-1) == OF_PERM_VIEW_ONLY,
			"negative machine_index must fail closed to OF_PERM_VIEW_ONLY");
		CHECK(openforge_net_get_machine_perm(FORGE_MAX_CLIENT_MACHINES) == OF_PERM_VIEW_ONLY,
			"out-of-range machine_index must fail closed to OF_PERM_VIEW_ONLY");
		CHECK(openforge_net_get_machine_perm(0) == OF_PERM_FULL,
			"valid machine_index 0 returns configured permission");
	}
	else CASE("https_only")
	{
		char url[256];
		s_mock_api_url = "http://attacker.example";
		firefight_stats_get_api_base_url(url, sizeof(url));
		CHECK(strcmp(url, "https://halostats.cc") == 0,
			"http:// stats.api_url must fall back to https://halostats.cc (got '%s')", url);

		s_mock_api_url = "attacker.example/no-scheme";
		firefight_stats_get_api_base_url(url, sizeof(url));
		CHECK(strcmp(url, "https://halostats.cc") == 0,
			"schemeless stats.api_url must fall back to https://halostats.cc (got '%s')", url);

		s_mock_api_url = "  https://mirror.halostats.cc/  ";
		firefight_stats_get_api_base_url(url, sizeof(url));
		CHECK(strcmp(url, "https://mirror.halostats.cc") == 0,
			"valid https:// override must be preserved (got '%s')", url);
	}
	return 0;
}
