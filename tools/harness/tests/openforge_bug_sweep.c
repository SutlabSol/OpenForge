/*
OPENFORGE_BUG_SWEEP.C (test)

Regression tests for Phase 1 OpenForge bug sweep fixes extracted from real sources:
- of_panel_truncate_text (port/openforge/src/openforge_ui_panels.c)
- fsb_append_bytes & fsb_append_str (port/openforge/src/openforge_runtime_tags.c)
- openforge_test_mode_toggle (port/openforge/src/openforge_test_mode.c)
- of_mem_read & of_mcc_mem_read (port/openforge/src/openforge_xbox_to_ce.c)
*/

#include "harness.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int s_fail_realloc = 0;

static void *test_realloc(void *p, size_t n)
{
	if (s_fail_realloc)
		return NULL;
	return realloc(p, n);
}

#define realloc test_realloc

struct forge_str_builder
{
	char *buf;
	size_t len;
	size_t cap;
	int failed;
};

struct of_mem_ctx
{
	uint8_t const *data;
	uint32_t size;
};

static int g_forge_session_enabled = 1;
static int s_stub_from_editor_active = 0;
static int s_stub_main_menu_active = 0;
static int s_stub_enter_calls = 0;
static int s_stub_return_calls = 0;

static struct
{
	int restore_pending;
} s_test_state;

static int openforge_test_mode_from_editor_active(void) { return s_stub_from_editor_active; }
static int openforge_test_mode_return_to_editor(void) { s_stub_return_calls++; return 1; }
static int openforge_test_mode_enter_from_editor(void) { s_stub_enter_calls++; return 1; }
static int forge_is_main_menu_active(void) { return s_stub_main_menu_active; }

#include "under_test.inc"

#undef realloc

static void test_truncate_aliasing(void)
{
	char buf[64];

	/* Fits in-place without truncation */
	strcpy(buf, "Rows 1-10 of 20");
	of_panel_truncate_text(buf, 400, 0, buf, sizeof(buf));
	CHECK(strcmp(buf, "Rows 1-10 of 20") == 0, "expected in-place fit '%s'", buf);

	/* Truncates in-place with ellipsis instead of wiping src first */
	strcpy(buf, "0123456789ABCDEFGHIJ");
	of_panel_truncate_text(buf, 10 * 7, 0, buf, sizeof(buf));
	CHECK(strcmp(buf, "0123456...") == 0, "expected truncated '%s'", buf);

	/* Zero pixel width produces empty string cleanly even when aliased */
	strcpy(buf, "non-empty");
	of_panel_truncate_text(buf, 0, 0, buf, sizeof(buf));
	CHECK(buf[0] == '\0', "expected empty buffer");

	/* Tiny dst_cap <= 4 copies prefix cleanly in-place */
	{
		char small[4] = "xyz";
		of_panel_truncate_text(small, 100, 0, small, sizeof(small));
		CHECK(strcmp(small, "xyz") == 0, "expected small prefix '%s'", small);
	}
}

static void test_str_builder_fail(void)
{
	struct forge_str_builder sb;
	memset(&sb, 0, sizeof(sb));

	s_fail_realloc = 0;
	CHECK(fsb_append_str(&sb, "hello") == 1, "initial append failed");
	CHECK(sb.failed == 0, "unexpected failed flag");
	CHECK(strcmp(sb.buf, "hello") == 0, "expected 'hello'");

	/* Simulated realloc OOM must latch sb.failed and reject later appends */
	s_fail_realloc = 1;
	{
		char big[10000];
		memset(big, 'A', sizeof(big) - 1u);
		big[sizeof(big) - 1u] = '\0';
		CHECK(fsb_append_bytes(&sb, big, sizeof(big) - 1u) == 0, "OOM append should fail");
	}
	CHECK(sb.failed == 1, "expected sb.failed latched after OOM");
	s_fail_realloc = 0;
	CHECK(fsb_append_str(&sb, "tail") == 0, "append after OOM should stay failed");
	CHECK(sb.failed == 1, "expected sb.failed to stay latched");

	free(sb.buf);
}

static void test_test_mode_guard(void)
{
	g_forge_session_enabled = 1;
	s_stub_main_menu_active = 0;
	s_stub_from_editor_active = 0;
	s_stub_enter_calls = 0;
	s_stub_return_calls = 0;

	/* Pending restore must block F6 re-entry into test mode or return */
	s_test_state.restore_pending = 1;
	CHECK(openforge_test_mode_toggle() == 0, "toggle must block while restore_pending");
	CHECK(s_stub_enter_calls == 0, "enter_from_editor must not run during restore_pending");
	CHECK(s_stub_return_calls == 0, "return_to_editor must not run during restore_pending");

	s_stub_from_editor_active = 1;
	CHECK(openforge_test_mode_toggle() == 0, "toggle return must block while restore_pending");
	CHECK(s_stub_return_calls == 0, "return calls must remain 0");

	/* Cleared restore_pending allows toggling normally */
	s_test_state.restore_pending = 0;
	CHECK(openforge_test_mode_toggle() == 1, "toggle should succeed once restore_pending clears");
	CHECK(s_stub_return_calls == 1, "expected return_to_editor to run once");
}

static void test_mem_read_bounds(void)
{
	uint8_t payload[8] = { 10, 20, 30, 40, 50, 60, 70, 80 };
	uint8_t out[8] = { 0 };
	struct of_mem_ctx ctx = { payload, (uint32_t)sizeof(payload) };

	CHECK(of_mcc_mem_read(&ctx, 2u, 4u, out) == 1, "valid read failed");
	CHECK(out[0] == 30 && out[3] == 60, "unexpected read payload");

	/* Overflow / out-of-bounds offset + size must fail cleanly */
	CHECK(of_mcc_mem_read(&ctx, 6u, 4u, out) == 0, "out-of-bounds read must fail");
	CHECK(of_mcc_mem_read(&ctx, 0xFFFFFFFCu, 8u, out) == 0, "wraparound read must fail");
}

int main(int argc, char **argv)
{
	char const *which = argc > 1 ? argv[1] : "";

	if (strcmp(which, "truncate_aliasing") == 0)
	{
		test_truncate_aliasing();
		return 0;
	}
	if (strcmp(which, "str_builder_fail") == 0)
	{
		test_str_builder_fail();
		return 0;
	}
	if (strcmp(which, "test_mode_guard") == 0)
	{
		test_test_mode_guard();
		return 0;
	}
	if (strcmp(which, "mem_read_bounds") == 0)
	{
		test_mem_read_bounds();
		return 0;
	}
	return 2;
}
