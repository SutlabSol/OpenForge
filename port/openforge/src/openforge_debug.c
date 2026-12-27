/*
 * OPENFORGE_DEBUG.C
 *
 * Always-on local OpenForge session telemetry and crash diagnostics.
 * Writes rolling logs to OpenForge/logs/openforge_debug.log and rich crash
 * reports + minidumps to OpenForge/logs/crash_YYYYMMDD_HHMMSS.{txt,dmp}.
 */

#include "cseries.h"
#include "openforge_version.h"
#include "openforge_debug.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#include <xtl.h>
typedef HANDLE HMODULE;
typedef struct _EXCEPTION_POINTERS EXCEPTION_POINTERS;
struct _EXCEPTION_RECORD {
	DWORD ExceptionCode;
	DWORD ExceptionFlags;
	struct _EXCEPTION_RECORD *ExceptionRecord;
	void *ExceptionAddress;
	DWORD NumberParameters;
	unsigned long ExceptionInformation[15];
};
typedef struct _EXCEPTION_RECORD EXCEPTION_RECORD;
typedef struct _CONTEXT CONTEXT;
#define GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS 0x00000004u
#define GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT 0x00000002u
#define MOVEFILE_REPLACE_EXISTING 0x00000001u
__declspec(dllimport) BOOL WINAPI MoveFileExA(LPCSTR lpExistingFileName, LPCSTR lpNewFileName, DWORD dwFlags);
__declspec(dllimport) HMODULE WINAPI GetModuleHandleA(LPCSTR lpModuleName);
__declspec(dllimport) BOOL WINAPI GetModuleHandleExA(DWORD dwFlags, LPCSTR lpModuleName, HMODULE *phModule);
__declspec(dllimport) DWORD WINAPI GetModuleFileNameA(HMODULE hModule, char *lpFilename, DWORD nSize);
__declspec(dllimport) HMODULE WINAPI LoadLibraryA(LPCSTR lpLibFileName);
__declspec(dllimport) HMODULE WINAPI LoadLibraryExA(LPCSTR lpLibFileName, HANDLE hFile, DWORD dwFlags);
__declspec(dllimport) BOOL WINAPI FreeLibrary(HMODULE hLibModule);
__declspec(dllimport) void *WINAPI GetProcAddress(HMODULE hModule, LPCSTR lpProcName);
__declspec(dllimport) BOOL WINAPI IsBadReadPtr(void const *lp, size_t ucb);
__declspec(dllimport) void WINAPI GetLocalTime(SYSTEMTIME *lpSystemTime);
__declspec(dllimport) HANDLE WINAPI GetCurrentProcess(void);
__declspec(dllimport) DWORD WINAPI GetCurrentProcessId(void);
__declspec(dllimport) DWORD WINAPI GetCurrentThreadId(void);
__declspec(dllimport) BOOL WINAPI FindClose(HANDLE hFindFile);
#endif

#undef fopen
#undef remove
#undef fwrite
#undef fflush
#undef fclose
#undef malloc
#undef free

extern void platform_translate_path(char const *xbox_path, char *out_host_path, size_t out_cap);
extern void *forge_host_fopen(char const *path, char const *mode);
extern int forge_host_remove(char const *path);
#define fopen(p, m) ((FILE *)forge_host_fopen((p), (m)))
#define remove forge_host_remove

#define OF_DBG_MAX_CRUMBS 64
#define OF_DBG_MAX_KEEP_CRASHES 10
#define OF_DBG_DIR "OpenForge/logs"
#define OF_DBG_LOG_PATH "OpenForge/logs/openforge_debug.log"
#define OF_DBG_PREV_LOG_PATH "OpenForge/logs/openforge_debug_prev.log"
#define OF_DBG_MARKER_PATH "OpenForge/logs/.session_active"

struct of_dbg_crumb
{
	uint32_t tick_ms;
	char category[16];
	char message[192];
};

static struct
{
	int initialized;
	int shutdown_clean;
	int prev_unclean;
	uint32_t start_tick_ms;
	FILE *fp;
	struct of_dbg_crumb crumbs[OF_DBG_MAX_CRUMBS];
	int crumb_head;
	int crumb_count;

	char map_name[128];
	int forge_mode;
	int active_modal;
	int test_mode;
	char stage[128];

	int n_trig_vols;
	int n_triggers;
	int n_encounters;
	int n_zstations;
	int n_audio;
	int n_lmap_pages;
	int map_mode;
	uint32_t hs_nodes;
	char last_crash_path[260];
} s_dbg;

static void dbg_ensure_dir(void)
{
#ifdef _WIN32
	char hp[1024];
	platform_translate_path("d:\\OpenForge", hp, sizeof(hp));
	_mkdir(hp);
	platform_translate_path("d:\\OpenForge\\logs", hp, sizeof(hp));
	_mkdir(hp);
	_mkdir("OpenForge");
	_mkdir("OpenForge\\logs");
#endif
}

static char const *dbg_exc_name(uint32_t code)
{
	switch (code)
	{
	case 0xC0000005u: return "EXCEPTION_ACCESS_VIOLATION";
	case 0xC000001Du: return "EXCEPTION_ILLEGAL_INSTRUCTION";
	case 0xC0000094u: return "EXCEPTION_INT_DIVIDE_BY_ZERO";
	case 0xC000008Cu: return "EXCEPTION_ARRAY_BOUNDS_EXCEEDED";
	case 0xC00000FDu: return "EXCEPTION_STACK_OVERFLOW";
	case 0x80000003u: return "EXCEPTION_BREAKPOINT";
	case 0xE0000001u: return "CRASH_ABORT_EXCEPTION";
	case 0xE0000002u: return "CRASH_INVALID_PARAMETER_EXCEPTION";
	default: return "UNKNOWN_EXCEPTION";
	}
}

void openforge_debug_init(void)
{
	FILE *mf;
	if (s_dbg.initialized)
		return;
	memset(&s_dbg, 0, sizeof(s_dbg));
	s_dbg.initialized = 1;
#ifdef _WIN32
	s_dbg.start_tick_ms = (uint32_t)GetTickCount();
#endif
	snprintf(s_dbg.map_name, sizeof(s_dbg.map_name), "(main_menu)");
	snprintf(s_dbg.stage, sizeof(s_dbg.stage), "idle");

	dbg_ensure_dir();

#ifdef _WIN32
	/* Check if previous session left an unclean marker */
	mf = fopen(OF_DBG_MARKER_PATH, "rb");
	if (mf)
	{
		s_dbg.prev_unclean = 1;
		fclose(mf);
	}
	mf = fopen(OF_DBG_MARKER_PATH, "wb");
	if (mf)
	{
		fprintf(mf, "OpenForge %s session started\n", OPENFORGE_VERSION_STRING);
		fclose(mf);
	}

	/* Rotate previous log cleanly */
	remove(OF_DBG_PREV_LOG_PATH);
	rename(OF_DBG_LOG_PATH, OF_DBG_PREV_LOG_PATH);
#endif

	s_dbg.fp = fopen(OF_DBG_LOG_PATH, "wb");
	openforge_debug_log("INIT", "OpenForge v%s session started (logging to %s)",
		OPENFORGE_VERSION_STRING, OF_DBG_LOG_PATH);
}

void openforge_debug_shutdown(void)
{
	if (!s_dbg.initialized)
		return;
	openforge_debug_log("SHUTDOWN", "Clean exit");
	if (s_dbg.fp)
	{
		fclose(s_dbg.fp);
		s_dbg.fp = NULL;
	}
	s_dbg.shutdown_clean = 1;
	remove(OF_DBG_MARKER_PATH);
	s_dbg.initialized = 0;
}

void openforge_debug_log(char const *category, char const *fmt, ...)
{
	va_list ap;
	char msg[192];
	uint32_t ms = 0;
	struct of_dbg_crumb *cr;

	if (!s_dbg.initialized)
		openforge_debug_init();

	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt ? fmt : "", ap);
	va_end(ap);

#ifdef _WIN32
	ms = (uint32_t)GetTickCount() - s_dbg.start_tick_ms;
#endif
	cr = &s_dbg.crumbs[s_dbg.crumb_head];
	s_dbg.crumb_head = (s_dbg.crumb_head + 1) % OF_DBG_MAX_CRUMBS;
	if (s_dbg.crumb_count < OF_DBG_MAX_CRUMBS)
		s_dbg.crumb_count++;

	cr->tick_ms = ms;
	snprintf(cr->category, sizeof(cr->category), "%s", (category && category[0]) ? category : "LOG");
	snprintf(cr->message, sizeof(cr->message), "%s", msg);

	if (s_dbg.fp)
	{
		fprintf(s_dbg.fp, "[%08lu ms][%-10s] %s\n", (unsigned long)ms, cr->category, cr->message);
		fflush(s_dbg.fp);
	}
}

void openforge_debug_set_context(char const *map_name, int forge_mode, int active_modal, int test_mode)
{
	if (!s_dbg.initialized)
		openforge_debug_init();
	if (map_name && map_name[0])
		snprintf(s_dbg.map_name, sizeof(s_dbg.map_name), "%s", map_name);
	s_dbg.forge_mode = forge_mode;
	s_dbg.active_modal = active_modal;
	s_dbg.test_mode = test_mode;
}

void openforge_debug_set_stage(char const *stage)
{
	if (!s_dbg.initialized)
		openforge_debug_init();
	snprintf(s_dbg.stage, sizeof(s_dbg.stage), "%s", (stage && stage[0]) ? stage : "idle");
	openforge_debug_log("STAGE", "%s", s_dbg.stage);
}

void openforge_debug_set_scenario_stats(
	int trig_vols,
	int triggers,
	int encounters,
	int zombie_stations,
	int audio_clips,
	int lightmap_pages,
	int map_mode,
	uint32_t est_hs_nodes)
{
	s_dbg.n_trig_vols = trig_vols;
	s_dbg.n_triggers = triggers;
	s_dbg.n_encounters = encounters;
	s_dbg.n_zstations = zombie_stations;
	s_dbg.n_audio = audio_clips;
	s_dbg.n_lmap_pages = lightmap_pages;
	s_dbg.map_mode = map_mode;
	s_dbg.hs_nodes = est_hs_nodes;
}

static void dbg_prune_old_crashes(void)
{
#ifdef _WIN32
	WIN32_FIND_DATAA fd;
	HANDLE h;
	char names[64][64];
	int count = 0;

	h = FindFirstFileA(OF_DBG_DIR "\\crash_*.txt", &fd);
	if (h == INVALID_HANDLE_VALUE)
		return;
	do
	{
		if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && count < 64)
			snprintf(names[count++], sizeof(names[0]), "%s", fd.cFileName);
	} while (FindNextFileA(h, &fd));
	FindClose(h);

	if (count <= OF_DBG_MAX_KEEP_CRASHES)
		return;
	/* Lexicographical ascending sort keeps newest crash_YYYYMMDD_HHMMSS at end */
	{
		int i, j;
		for (i = 0; i + 1 < count; i++)
		{
			for (j = i + 1; j < count; j++)
			{
				if (strcmp(names[i], names[j]) > 0)
				{
					char tmp[64];
					snprintf(tmp, sizeof(tmp), "%s", names[i]);
					snprintf(names[i], sizeof(names[0]), "%s", names[j]);
					snprintf(names[j], sizeof(names[0]), "%s", tmp);
				}
			}
		}
		for (i = 0; i < count - OF_DBG_MAX_KEEP_CRASHES; i++)
		{
			char ptxt[320], pdmp[320], *dot;
			snprintf(ptxt, sizeof(ptxt), "%s\\%s", OF_DBG_DIR, names[i]);
			remove(ptxt);
			snprintf(pdmp, sizeof(pdmp), "%s\\%s", OF_DBG_DIR, names[i]);
			dot = strrchr(pdmp, '.');
			if (dot)
			{
				snprintf(dot, 8, ".dmp");
				remove(pdmp);
			}
		}
	}
#endif
}

int openforge_debug_write_crash_report_ex(
	void *exception_pointers_or_null,
	char const *reason_or_null,
	char *out_path_opt,
	size_t out_path_cap)
{
	char txt_path[260];
	char dmp_path[260];
	FILE *cf;
	int i, start;
	static char const *const s_mode_names[4] = { "STANDARD MP", "CAMPAIGN", "FIREFIGHT", "ZOMBIES SURVIVAL" };

	dbg_ensure_dir();

#ifdef _WIN32
	{
		SYSTEMTIME st;
		GetLocalTime(&st);
		snprintf(txt_path, sizeof(txt_path), "%s\\crash_%04u%02u%02u_%02u%02u%02u.txt",
			OF_DBG_DIR, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
		snprintf(dmp_path, sizeof(dmp_path), "%s\\crash_%04u%02u%02u_%02u%02u%02u.dmp",
			OF_DBG_DIR, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
	}
#else
	snprintf(txt_path, sizeof(txt_path), "OpenForge/logs/crash_report.txt");
	snprintf(dmp_path, sizeof(dmp_path), "OpenForge/logs/crash_report.dmp");
#endif

	cf = fopen(txt_path, "wb");
	if (!cf)
		return 0;

	fprintf(cf, "========================================================================\n");
	fprintf(cf, "OpenForge v%s Local Crash & Debug Report\n", OPENFORGE_VERSION_STRING);
	fprintf(cf, "========================================================================\n");
	if (reason_or_null && reason_or_null[0])
		fprintf(cf, "Reason: %s\n", reason_or_null);

#ifdef _WIN32
	{
		HMODULE main_mod = GetModuleHandleA(NULL);
		fprintf(cf, "Module Base: %p (OpenForge.exe)\n", (void *)main_mod);
		if (exception_pointers_or_null)
		{
			EXCEPTION_POINTERS *ep = (EXCEPTION_POINTERS *)exception_pointers_or_null;
			EXCEPTION_RECORD *rec = ep->ExceptionRecord;
			CONTEXT *ctx = ep->ContextRecord;
			uintptr_t addr = rec ? (uintptr_t)rec->ExceptionAddress : 0u;
			uintptr_t base = (uintptr_t)main_mod;
			fprintf(cf, "Exception: 0x%08lX (%s)\n",
				rec ? (unsigned long)rec->ExceptionCode : 0ul,
				rec ? dbg_exc_name((uint32_t)rec->ExceptionCode) : "NONE");
			if (rec && rec->NumberParameters >= 2 && rec->ExceptionCode == 0xC0000005u)
			{
				fprintf(cf, "Faulting Access: %s address 0x%08lX\n",
					rec->ExceptionInformation[0] ? "WRITE" : "READ",
					(unsigned long)rec->ExceptionInformation[1]);
			}
			fprintf(cf, "Fault Address: 0x%08lX (RVA +0x%08lX)\n",
				(unsigned long)addr,
				(addr >= base) ? (unsigned long)(addr - base) : 0ul);
			if (ctx)
			{
				fprintf(cf, "Registers: EIP=%08lX ESP=%08lX EBP=%08lX EAX=%08lX EBX=%08lX ECX=%08lX EDX=%08lX ESI=%08lX EDI=%08lX\n",
					(unsigned long)ctx->Eip, (unsigned long)ctx->Esp, (unsigned long)ctx->Ebp,
					(unsigned long)ctx->Eax, (unsigned long)ctx->Ebx, (unsigned long)ctx->Ecx,
					(unsigned long)ctx->Edx, (unsigned long)ctx->Esi, (unsigned long)ctx->Edi);
			}
			/* EBP Stack Walk with Module + RVA */
			fprintf(cf, "\n--- Stack Backtrace (EBP Chain) ---\n");
			if (ctx)
			{
				DWORD const *frame = (DWORD const *)(uintptr_t)ctx->Ebp;
				int depth;
				for (depth = 0; depth < 32 && frame && !IsBadReadPtr(frame, 8); depth++)
				{
					DWORD ret_va = frame[1];
					HMODULE hm = NULL;
					char mod_name[MAX_PATH] = "unknown";
					uintptr_t mod_base = 0;
					if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
						(LPCSTR)(uintptr_t)ret_va, &hm) && hm)
					{
						char full[MAX_PATH];
						char *leaf;
						if (GetModuleFileNameA(hm, full, MAX_PATH))
						{
							leaf = strrchr(full, '\\');
							snprintf(mod_name, sizeof(mod_name), "%s", leaf ? leaf + 1 : full);
						}
						mod_base = (uintptr_t)hm;
					}
					fprintf(cf, "  #%02d  0x%08lX  (%s + 0x%08lX)\n",
						depth, (unsigned long)ret_va, mod_name,
						(ret_va >= mod_base) ? (unsigned long)(ret_va - mod_base) : 0ul);
					if ((DWORD const *)(uintptr_t)frame[0] <= frame)
						break;
					frame = (DWORD const *)(uintptr_t)frame[0];
				}
			}
		}
	}
#endif

	fprintf(cf, "\n--- OpenForge Session State ---\n");
	fprintf(cf, "Active Map: %s\n", s_dbg.map_name[0] ? s_dbg.map_name : "(none)");
	fprintf(cf, "Forge Mode: %d  | Active Modal: %d | Test Mode [F6]: %d\n",
		s_dbg.forge_mode, s_dbg.active_modal, s_dbg.test_mode);
	fprintf(cf, "Last Bake / Action Stage: %s\n", s_dbg.stage);
	fprintf(cf, "Scenario: mode=%s trig_vols=%d triggers=%d encounters=%d zombies_stations=%d audio=%d lmap_pages=%d hs_nodes=%lu\n",
		s_mode_names[(uint32_t)s_dbg.map_mode % 4u],
		s_dbg.n_trig_vols, s_dbg.n_triggers, s_dbg.n_encounters,
		s_dbg.n_zstations, s_dbg.n_audio, s_dbg.n_lmap_pages,
		(unsigned long)s_dbg.hs_nodes);

	fprintf(cf, "\n--- Recent Breadcrumbs (last %d) ---\n", s_dbg.crumb_count);
	start = (s_dbg.crumb_head - s_dbg.crumb_count + OF_DBG_MAX_CRUMBS) % OF_DBG_MAX_CRUMBS;
	for (i = 0; i < s_dbg.crumb_count; i++)
	{
		struct of_dbg_crumb const *cr = &s_dbg.crumbs[(start + i) % OF_DBG_MAX_CRUMBS];
		fprintf(cf, "  [%08lu ms][%-10s] %s\n", (unsigned long)cr->tick_ms, cr->category, cr->message);
	}
	fclose(cf);

	/* Also write local .dmp when real exception pointers exist */
#ifdef _WIN32
	if (exception_pointers_or_null)
	{
#ifndef LOAD_LIBRARY_SEARCH_SYSTEM32
#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x00000800u
#endif
		HMODULE dbghelp = LoadLibraryExA("dbghelp.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
		if (dbghelp)
		{
			typedef BOOL (WINAPI *MiniDumpFn)(HANDLE, DWORD, HANDLE, DWORD, void *, void *, void *);
			MiniDumpFn pMiniDumpWriteDump = (MiniDumpFn)GetProcAddress(dbghelp, "MiniDumpWriteDump");
			if (pMiniDumpWriteDump)
			{
				HANDLE hf = CreateFileA(dmp_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
				if (hf != INVALID_HANDLE_VALUE)
				{
					struct
					{
						DWORD ThreadId;
						EXCEPTION_POINTERS *ExceptionPointers;
						BOOL ClientPointers;
					} mei;
					mei.ThreadId = GetCurrentThreadId();
					mei.ExceptionPointers = (EXCEPTION_POINTERS *)exception_pointers_or_null;
					mei.ClientPointers = FALSE;
					pMiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), hf, 0 /* MiniDumpNormal */, &mei, NULL, NULL);
					CloseHandle(hf);
				}
			}
			FreeLibrary(dbghelp);
		}
	}
#endif

	snprintf(s_dbg.last_crash_path, sizeof(s_dbg.last_crash_path), "%s", txt_path);
	if (out_path_opt && out_path_cap > 0)
		snprintf(out_path_opt, out_path_cap, "%s", txt_path);
	dbg_prune_old_crashes();
	return 1;
}

void openforge_debug_write_crash_report(void *exception_pointers_or_null, char const *reason_or_null)
{
	openforge_debug_write_crash_report_ex(exception_pointers_or_null, reason_or_null, NULL, 0);
}

int openforge_debug_last_session_crashed(char *out_path, size_t out_sz)
{
	if (!s_dbg.prev_unclean)
		return 0;
#ifdef _WIN32
	{
		WIN32_FIND_DATAA fd;
		HANDLE h = FindFirstFileA(OF_DBG_DIR "\\crash_*.txt", &fd);
		char newest[64] = "";
		if (h != INVALID_HANDLE_VALUE)
		{
			do
			{
				if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && strcmp(fd.cFileName, newest) > 0)
					snprintf(newest, sizeof(newest), "%s", fd.cFileName);
			} while (FindNextFileA(h, &fd));
			FindClose(h);
		}
		if (out_path && out_sz > 0)
		{
			if (newest[0]) snprintf(out_path, out_sz, "%s\\%s", OF_DBG_DIR, newest);
			else snprintf(out_path, out_sz, "%s", OF_DBG_PREV_LOG_PATH);
		}
	}
#else
	if (out_path && out_sz > 0) snprintf(out_path, out_sz, "%s", OF_DBG_PREV_LOG_PATH);
#endif
	return 1;
}

extern void openforge_ui_draw_panel_box(short x0, short y0, short w, short h);
extern void openforge_ui_draw_str(int large, long font, short x, short y, char const *ascii, uint32_t argb);

void openforge_debug_draw_hud_pill(short win_x0, short win_y0, short win_x1, short win_y1, long font_index)
{
	short pw = 340, ph = 64;
	short px0 = (short)(win_x1 - pw - 12);
	short py0 = (short)(win_y0 + 12);
	char l2[128];

	if (px0 < win_x0 + 8) px0 = (short)(win_x0 + 8);
	if (py0 + ph > win_y1 - 8) return;

	openforge_ui_draw_panel_box(px0, py0, pw, ph);
	openforge_ui_draw_str(1, font_index, (short)(px0 + 10), (short)(py0 + 4), "OPENFORGE DEBUG LOG  [OK]", 0xFF55FF99u);
	openforge_ui_draw_str(0, font_index, (short)(px0 + 10), (short)(py0 + 26), "SESSION: OpenForge/logs/openforge_debug.log", 0xFFE0F0FFu);
	snprintf(l2, sizeof(l2), "AUTO CRASH DUMP: ON | STAGE: %.22s", s_dbg.stage[0] ? s_dbg.stage : "idle");
	openforge_ui_draw_str(0, font_index, (short)(px0 + 10), (short)(py0 + 44), l2, 0xFF6EC6FFu);
}

int openforge_debug_run_self_test(void)
{
	char crash_path[260] = "";
	char buf[4096];
	FILE *f;
	int has_log = 0, has_crash = 0;

	openforge_debug_init();
	openforge_debug_set_context("bloodgulch", 1, 2, 1);
	openforge_debug_set_stage("openforge_debug_self_test");
	openforge_debug_log("TEST", "OpenForge debug self-test synthetic breadcrumb");
	if (!openforge_debug_write_crash_report_ex(NULL, "openforge_debug_synthetic_test", crash_path, sizeof(crash_path)) || !crash_path[0])
	{
		fprintf(stderr, "OPENFORGE DEBUG TEST FAIL: crash report write failed\n");
		openforge_debug_shutdown();
		return 0;
	}
	openforge_debug_shutdown();

	f = fopen(OF_DBG_LOG_PATH, "rb");
	if (f)
	{
		size_t nr = fread(buf, 1, sizeof(buf) - 1u, f);
		buf[nr] = '\0';
		fclose(f);
		has_log = (strstr(buf, "OpenForge debug self-test synthetic breadcrumb") != NULL);
	}
	f = fopen(crash_path, "rb");
	if (f)
	{
		size_t nr = fread(buf, 1, sizeof(buf) - 1u, f);
		buf[nr] = '\0';
		fclose(f);
		has_crash = (strstr(buf, "openforge_debug_synthetic_test") != NULL && strstr(buf, "bloodgulch") != NULL);
	}
	remove(crash_path);
	printf("OPENFORGE DEBUG TEST %s: log=%d crash=%d (%s)\n",
		(has_log && has_crash) ? "PASS" : "FAIL", has_log, has_crash, crash_path);
	return (has_log && has_crash) ? 1 : 0;
}
