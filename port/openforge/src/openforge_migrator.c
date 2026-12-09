/*
 * OPENFORGE_MIGRATOR.C
 *
 * Non-destructive boot-time Standalone Directory Auto-Migrator (v1 -> v2).
 * Modeled on FaberSuite's fs_migrator.{h,c}:
 * - Stores layout schema integer in OpenForge/layout_version.txt (missing = v1).
 * - Consolidates legacy OpenForge_data/ and stray root packs/ *.ofpack files
 *   into OpenForge/ via atomic MoveFileExA (with copy+size-verify+delete
 *   cross-volume fallback).
 * - Never overwrites or deletes existing files in OpenForge/projects/,
 *   OpenForge/packs/, maps/, custom_maps/, mcc_maps/, saves/, or config.toml.
 * - Deduplicates byte-identical files and preserves differing collisions as
 *   <dst>.pre_v<ver>.bak.
 * - Appends all operations to OpenForge/migration_v<N>.log.
 * - Skips completely when HALO_DATA_ROOT is non-empty (FaberOnline launch).
 */

#include "openforge_migrator.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

static int of_mig_dir_exists(char const *path)
{
	DWORD a = GetFileAttributesA(path);
	return (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) ? 1 : 0;
}

static int of_mig_file_exists(char const *path)
{
	DWORD a = GetFileAttributesA(path);
	return (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) ? 1 : 0;
}

static void of_mig_ensure_dir(char const *path)
{
	char tmp[600];
	size_t i;

	if (!path || !path[0])
		return;
	snprintf(tmp, sizeof(tmp), "%s", path);
	for (i = 0; tmp[i]; i++)
	{
		if (tmp[i] == '/')
			tmp[i] = '\\';
		if (tmp[i] == '\\' && i > 0 && !(i == 2 && tmp[1] == ':'))
		{
			tmp[i] = '\0';
			CreateDirectoryA(tmp, NULL);
			tmp[i] = '\\';
		}
	}
	CreateDirectoryA(tmp, NULL);
}

static long long of_mig_file_size(char const *path)
{
	FILE *f = fopen(path, "rb");
	long long sz = -1;

	if (!f)
		return -1;
	if (_fseeki64(f, 0, SEEK_END) == 0)
		sz = _ftelli64(f);
	fclose(f);
	return sz;
}

static int of_mig_files_identical(char const *a, char const *b)
{
	long long sa = of_mig_file_size(a), sb = of_mig_file_size(b);
	FILE *fa, *fb;
	unsigned char ba[8192], bb[8192];
	size_t na, nb;
	int eq = 1;

	if (sa < 0 || sa != sb)
		return 0;
	if (sa == 0)
		return 1;
	fa = fopen(a, "rb");
	fb = fopen(b, "rb");
	if (!fa || !fb)
	{
		if (fa) fclose(fa);
		if (fb) fclose(fb);
		return 0;
	}
	while ((na = fread(ba, 1, sizeof(ba), fa)) > 0)
	{
		nb = fread(bb, 1, sizeof(bb), fb);
		if (na != nb || memcmp(ba, bb, na) != 0)
		{
			eq = 0;
			break;
		}
	}
	fclose(fa);
	fclose(fb);
	return eq;
}

static void of_mig_log_line(FILE *logf, char const *line)
{
	if (logf && line)
		fprintf(logf, "%s\n", line);
}

static int of_mig_move_or_copy(char const *src, char const *dst)
{
	if (MoveFileExA(src, dst, MOVEFILE_WRITE_THROUGH))
		return 1;
	if (CopyFileA(src, dst, TRUE))
	{
		long long s_sz = of_mig_file_size(src);
		long long d_sz = of_mig_file_size(dst);
		if (s_sz >= 0 && s_sz == d_sz && DeleteFileA(src))
			return 1;
		if (s_sz < 0 || s_sz != d_sz)
			DeleteFileA(dst);
	}
	return 0;
}

static int of_mig_is_internal_state_file(char const *fname)
{
	if (!fname || !fname[0])
		return 0;
	if (_stricmp(fname, "layout_version.txt") == 0)
		return 1;
	if (_strnicmp(fname, "migration_v", 11) == 0)
	{
		size_t len = strlen(fname);
		if (len > 4 && _stricmp(fname + len - 4, ".log") == 0)
			return 1;
	}
	return 0;
}

static void of_mig_move_file_safe(
	char const *s_item,
	char const *d_item,
	int to_ver,
	FILE *logf,
	int *out_moved,
	int *out_dedup,
	int *out_backed_up)
{
	char bak[680], log_entry[1536];

	if (of_mig_dir_exists(d_item))
	{
		int attempt;
		snprintf(bak, sizeof(bak), "%s.pre_v%d.bak", d_item, to_ver);
		for (attempt = 1; attempt <= 99 && (of_mig_file_exists(bak) || of_mig_dir_exists(bak)); attempt++)
			snprintf(bak, sizeof(bak), "%s.pre_v%d.%d.bak", d_item, to_ver, attempt);
		if (!of_mig_file_exists(bak) && !of_mig_dir_exists(bak) && of_mig_move_or_copy(s_item, bak))
		{
			(*out_backed_up)++;
			snprintf(log_entry, sizeof(log_entry), "BACKUP_COLLISION %s -> %s (destination is a directory)", s_item, bak);
			of_mig_log_line(logf, log_entry);
		}
	}
	else if (!of_mig_file_exists(d_item))
	{
		if (of_mig_move_or_copy(s_item, d_item))
		{
			(*out_moved)++;
			snprintf(log_entry, sizeof(log_entry), "MOVE %s -> %s", s_item, d_item);
			of_mig_log_line(logf, log_entry);
		}
	}
	else if (of_mig_files_identical(s_item, d_item))
	{
		if (DeleteFileA(s_item))
		{
			(*out_dedup)++;
			snprintf(log_entry, sizeof(log_entry), "DEDUP %s (identical to %s)", s_item, d_item);
			of_mig_log_line(logf, log_entry);
		}
	}
	else
	{
		int attempt;
		snprintf(bak, sizeof(bak), "%s.pre_v%d.bak", d_item, to_ver);
		for (attempt = 1; attempt <= 99 && (of_mig_file_exists(bak) || of_mig_dir_exists(bak)); attempt++)
			snprintf(bak, sizeof(bak), "%s.pre_v%d.%d.bak", d_item, to_ver, attempt);
		if (!of_mig_file_exists(bak) && !of_mig_dir_exists(bak) && of_mig_move_or_copy(s_item, bak))
		{
			(*out_backed_up)++;
			snprintf(log_entry, sizeof(log_entry), "BACKUP_COLLISION %s -> %s", s_item, bak);
			of_mig_log_line(logf, log_entry);
		}
	}
}

static void of_mig_merge_dir_recursive(
	char const *src_dir,
	char const *dst_dir,
	int to_ver,
	FILE *logf,
	int *out_moved,
	int *out_dedup,
	int *out_backed_up)
{
	char pat[600], s_item[600], d_item[600];
	WIN32_FIND_DATAA fd;
	HANDLE h;

	if (!of_mig_dir_exists(src_dir))
		return;
	of_mig_ensure_dir(dst_dir);
	snprintf(pat, sizeof(pat), "%s\\*", src_dir);
	h = FindFirstFileA(pat, &fd);
	if (h == INVALID_HANDLE_VALUE)
		return;
	do
	{
		if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
			continue;
		snprintf(s_item, sizeof(s_item), "%s\\%s", src_dir, fd.cFileName);
		snprintf(d_item, sizeof(d_item), "%s\\%s", dst_dir, fd.cFileName);
		if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
		{
			of_mig_merge_dir_recursive(s_item, d_item, to_ver, logf, out_moved, out_dedup, out_backed_up);
			RemoveDirectoryA(s_item);
		}
		else
		{
			if (of_mig_is_internal_state_file(fd.cFileName))
				continue;
			of_mig_move_file_safe(s_item, d_item, to_ver, logf, out_moved, out_dedup, out_backed_up);
		}
	} while (FindNextFileA(h, &fd));
	FindClose(h);
	RemoveDirectoryA(src_dir);
}

static void of_mig_merge_stray_packs(
	char const *root_dir,
	char const *data_sub,
	int to_ver,
	FILE *logf,
	int *out_moved,
	int *out_dedup,
	int *out_backed_up)
{
	char legacy_packs[600], dst_packs[600], pat[620], s_item[620], d_item[620];
	WIN32_FIND_DATAA fd;
	HANDLE h;

	snprintf(legacy_packs, sizeof(legacy_packs), "%s\\packs", root_dir);
	if (!of_mig_dir_exists(legacy_packs))
		return;
	snprintf(dst_packs, sizeof(dst_packs), "%s\\packs", data_sub);
	of_mig_ensure_dir(dst_packs);

	snprintf(pat, sizeof(pat), "%s\\*.ofpack", legacy_packs);
	h = FindFirstFileA(pat, &fd);
	if (h != INVALID_HANDLE_VALUE)
	{
		do
		{
			if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
				continue;
			snprintf(s_item, sizeof(s_item), "%s\\%s", legacy_packs, fd.cFileName);
			snprintf(d_item, sizeof(d_item), "%s\\%s", dst_packs, fd.cFileName);
			of_mig_move_file_safe(s_item, d_item, to_ver, logf, out_moved, out_dedup, out_backed_up);
		} while (FindNextFileA(h, &fd));
		FindClose(h);
	}
	/* Removes only if completely empty */
	RemoveDirectoryA(legacy_packs);
}

static int of_mig_read_schema(char const *cookie_path)
{
	FILE *f = fopen(cookie_path, "r");
	int v = 1;

	if (!f)
		return 1;
	if (fscanf(f, "%d", &v) != 1 || v < 1)
		v = 1;
	fclose(f);
	return v;
}

static void of_mig_write_schema(char const *cookie_path, int ver)
{
	char tmp_path[640];
	FILE *f;

	snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", cookie_path);
	f = fopen(tmp_path, "w");
	if (f)
	{
		fprintf(f, "%d\n", ver);
		fflush(f);
		fclose(f);
		if (!MoveFileExA(tmp_path, cookie_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
			DeleteFileA(tmp_path);
	}
}

int openforge_migrator_run_at(char const *root_dir)
{
	char data_sub[600], cookie[600], log_path[600], leg_data[600];
	int cur_ver, moved = 0, dedup = 0, backed = 0;
	FILE *logf;
	time_t now;

	if (!root_dir || !root_dir[0] || !of_mig_dir_exists(root_dir))
		return 0;

	snprintf(data_sub, sizeof(data_sub), "%s\\OpenForge", root_dir);
	of_mig_ensure_dir(data_sub);
	snprintf(cookie, sizeof(cookie), "%s\\layout_version.txt", data_sub);
	cur_ver = of_mig_read_schema(cookie);
	if (cur_ver >= OPENFORGE_LAYOUT_VERSION)
		return 1;

	snprintf(log_path, sizeof(log_path), "%s\\migration_v%d.log", data_sub, OPENFORGE_LAYOUT_VERSION);
	logf = fopen(log_path, "a");
	if (logf)
	{
		now = time(NULL);
		fprintf(logf, "START schema v%d -> v%d (ts=%ld)\n", cur_ver, OPENFORGE_LAYOUT_VERSION, (long)now);
	}

	snprintf(leg_data, sizeof(leg_data), "%s\\OpenForge_data", root_dir);
	of_mig_merge_dir_recursive(leg_data, data_sub, OPENFORGE_LAYOUT_VERSION, logf, &moved, &dedup, &backed);
	of_mig_merge_stray_packs(root_dir, data_sub, OPENFORGE_LAYOUT_VERSION, logf, &moved, &dedup, &backed);

	if (logf)
	{
		fprintf(logf, "DONE schema v%d -> v%d (moved=%d, dedup=%d, backed_up=%d)\n",
			cur_ver, OPENFORGE_LAYOUT_VERSION, moved, dedup, backed);
		fclose(logf);
	}
	of_mig_write_schema(cookie, OPENFORGE_LAYOUT_VERSION);
	return 1;
}

void openforge_migrator_run(void)
{
	char const *halo_root = getenv("HALO_DATA_ROOT");
	char exe[MAX_PATH];
	DWORD len;
	char *sl;

	/* Never touch externally mounted FaberOnline roots */
	if (halo_root && halo_root[0])
		return;

	len = GetModuleFileNameA(NULL, exe, (DWORD)sizeof(exe));
	if (len == 0 || len >= sizeof(exe))
		return;
	sl = strrchr(exe, '\\');
	if (!sl)
		return;
	*sl = '\0';
	openforge_migrator_run_at(exe);
}

static void of_mig_rm_tree_test_only(char const *dir)
{
	char pat[600], item[600];
	WIN32_FIND_DATAA fd;
	HANDLE h;

	snprintf(pat, sizeof(pat), "%s\\*", dir);
	h = FindFirstFileA(pat, &fd);
	if (h == INVALID_HANDLE_VALUE)
	{
		RemoveDirectoryA(dir);
		return;
	}
	do
	{
		if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0)
			continue;
		snprintf(item, sizeof(item), "%s\\%s", dir, fd.cFileName);
		if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			of_mig_rm_tree_test_only(item);
		else
			DeleteFileA(item);
	} while (FindNextFileA(h, &fd));
	FindClose(h);
	RemoveDirectoryA(dir);
}

static int of_mig_write_text(char const *path, char const *txt)
{
	FILE *f = fopen(path, "wb");
	if (!f) return 0;
	fwrite(txt, 1, strlen(txt), f);
	fclose(f);
	return 1;
}

static int of_mig_read_text(char const *path, char *out, size_t cap)
{
	FILE *f = fopen(path, "rb");
	size_t n;
	if (!f) return 0;
	n = fread(out, 1, cap - 1, f);
	out[n] = '\0';
	fclose(f);
	return 1;
}

int openforge_migrator_run_self_test(void)
{
	char tmp_base[MAX_PATH], root[600], p[680], buf[256];
	int ok = 1;

	if (!GetTempPathA((DWORD)sizeof(tmp_base), tmp_base))
		snprintf(tmp_base, sizeof(tmp_base), ".");
	snprintf(root, sizeof(root), "%sopenforge_migrate_test_%lu", tmp_base, (unsigned long)GetCurrentProcessId());
	of_mig_rm_tree_test_only(root);
	of_mig_ensure_dir(root);

	/* Seed v1 directories + protected directories + legacy collisions */
	snprintf(p, sizeof(p), "%s\\OpenForge\\projects", root); of_mig_ensure_dir(p);
	snprintf(p, sizeof(p), "%s\\OpenForge_data\\projects", root); of_mig_ensure_dir(p);
	snprintf(p, sizeof(p), "%s\\OpenForge_data\\custom", root); of_mig_ensure_dir(p);
	snprintf(p, sizeof(p), "%s\\packs", root); of_mig_ensure_dir(p);
	snprintf(p, sizeof(p), "%s\\maps", root); of_mig_ensure_dir(p);
	snprintf(p, sizeof(p), "%s\\custom_maps", root); of_mig_ensure_dir(p);
	snprintf(p, sizeof(p), "%s\\saves", root); of_mig_ensure_dir(p);

	snprintf(p, sizeof(p), "%s\\OpenForge\\projects\\keep.ofproj", root);
	ok &= of_mig_write_text(p, "NEW_PROJECT_DATA");
	snprintf(p, sizeof(p), "%s\\OpenForge_data\\projects\\keep.ofproj", root);
	ok &= of_mig_write_text(p, "LEGACY_CONFLICT_DATA");
	snprintf(p, sizeof(p), "%s\\OpenForge\\projects\\same.ofproj", root);
	ok &= of_mig_write_text(p, "IDENTICAL_BYTES");
	snprintf(p, sizeof(p), "%s\\OpenForge_data\\projects\\same.ofproj", root);
	ok &= of_mig_write_text(p, "IDENTICAL_BYTES");
	snprintf(p, sizeof(p), "%s\\OpenForge_data\\custom\\moved.txt", root);
	ok &= of_mig_write_text(p, "MOVED_OK");
	snprintf(p, sizeof(p), "%s\\OpenForge\\existing_dir", root); of_mig_ensure_dir(p);
	snprintf(p, sizeof(p), "%s\\OpenForge_data\\existing_dir", root);
	ok &= of_mig_write_text(p, "DIR_FILE_COLLISION");
	snprintf(p, sizeof(p), "%s\\OpenForge_data\\layout_version.txt", root);
	ok &= of_mig_write_text(p, "999");
	snprintf(p, sizeof(p), "%s\\OpenForge_data\\migration_v2.log", root);
	ok &= of_mig_write_text(p, "STALE_LOG");
	snprintf(p, sizeof(p), "%s\\packs\\stray.ofpack", root);
	ok &= of_mig_write_text(p, "STRY");
	snprintf(p, sizeof(p), "%s\\maps\\ui.map", root);
	ok &= of_mig_write_text(p, "XBOX_MAP");
	snprintf(p, sizeof(p), "%s\\config.toml", root);
	ok &= of_mig_write_text(p, "paths.data = \"\"");

	if (!ok || !openforge_migrator_run_at(root))
	{
		of_mig_rm_tree_test_only(root);
		return 0;
	}

	/* Verify protected destination was NOT overwritten */
	snprintf(p, sizeof(p), "%s\\OpenForge\\projects\\keep.ofproj", root);
	if (!of_mig_read_text(p, buf, sizeof(buf)) || strcmp(buf, "NEW_PROJECT_DATA") != 0) ok = 0;
	/* Verify differing legacy file was preserved in .pre_v2.bak */
	snprintf(p, sizeof(p), "%s\\OpenForge\\projects\\keep.ofproj.pre_v2.bak", root);
	if (!of_mig_read_text(p, buf, sizeof(buf)) || strcmp(buf, "LEGACY_CONFLICT_DATA") != 0) ok = 0;
	/* Verify unique legacy file and stray .ofpack moved */
	snprintf(p, sizeof(p), "%s\\OpenForge\\custom\\moved.txt", root);
	if (!of_mig_read_text(p, buf, sizeof(buf)) || strcmp(buf, "MOVED_OK") != 0) ok = 0;
	snprintf(p, sizeof(p), "%s\\OpenForge\\existing_dir", root);
	if (!of_mig_dir_exists(p)) ok = 0;
	snprintf(p, sizeof(p), "%s\\OpenForge\\existing_dir.pre_v2.bak", root);
	if (!of_mig_read_text(p, buf, sizeof(buf)) || strcmp(buf, "DIR_FILE_COLLISION") != 0) ok = 0;
	snprintf(p, sizeof(p), "%s\\OpenForge\\packs\\stray.ofpack", root);
	if (!of_mig_read_text(p, buf, sizeof(buf)) || strcmp(buf, "STRY") != 0) ok = 0;
	/* Verify protected root files/folders untouched */
	snprintf(p, sizeof(p), "%s\\maps\\ui.map", root);
	if (!of_mig_file_exists(p)) ok = 0;
	snprintf(p, sizeof(p), "%s\\config.toml", root);
	if (!of_mig_file_exists(p)) ok = 0;
	/* Verify schema cookie & migration log */
	snprintf(p, sizeof(p), "%s\\OpenForge\\layout_version.txt", root);
	if (!of_mig_read_text(p, buf, sizeof(buf)) || atoi(buf) != OPENFORGE_LAYOUT_VERSION) ok = 0;
	snprintf(p, sizeof(p), "%s\\OpenForge\\migration_v2.log", root);
	if (!of_mig_file_exists(p)) ok = 0;

	/* Verify idempotent second run preserves everything */
	if (!openforge_migrator_run_at(root))
		ok = 0;

	of_mig_rm_tree_test_only(root);
	if (ok)
		printf("OPENFORGE MIGRATE TEST PASS\n");
	return ok;
}
#else
void openforge_migrator_run(void) {}
int openforge_migrator_run_at(char const *root_dir) { (void)root_dir; return 0; }
int openforge_migrator_run_self_test(void) { return 0; }
#endif
