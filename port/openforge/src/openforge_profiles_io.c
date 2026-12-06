/*
 * OPENFORGE_PROFILES_IO.C
 *
 * Platform-layer (C11) TOML parser, SHA-256 + Ed25519 verification,
 * catalog JSON parser, and HTTPS download wrapper for .ofprofile bundles.
 */

#include "openforge_profiles.h"
#include "tomlc17.h"
#include "monocypher-ed25519.h"
#include "update.h"
#include "../../linux/game/mcc_sha256.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void pio_copy_str(char *dst, size_t cap, char const *src)
{
	if (!dst || cap == 0)
		return;
	if (!src)
	{
		dst[0] = '\0';
		return;
	}
	snprintf(dst, cap, "%s", src);
}

void of_prof_io_sha256_hex(void const *data, size_t len, char out_hex[65])
{
	static char const hex[] = "0123456789abcdef";
	struct mcc_sha256 ctx;
	unsigned char digest[32];
	size_t i;

	memset(out_hex, 0, 65);
	mcc_sha256_begin(&ctx);
	if (data && len > 0)
	{
		size_t off = 0;
		while (off < len)
		{
			size_t chunk = len - off;
			if (chunk > (1u << 20))
				chunk = (1u << 20);
			mcc_sha256_add(&ctx, (unsigned char const *)data + off, (int)chunk);
			off += chunk;
		}
	}
	mcc_sha256_end(&ctx, digest);
	for (i = 0; i < 32; i++)
	{
		out_hex[i * 2 + 0] = hex[(digest[i] >> 4) & 0x0F];
		out_hex[i * 2 + 1] = hex[digest[i] & 0x0F];
	}
	out_hex[64] = '\0';
}

int of_prof_io_sha256_file_hex(char const *path, char out_hex[65])
{
	FILE *f;
	long sz;
	void *buf;
	size_t nr;

	if (!path || !path[0])
		return 0;
	f = fopen(path, "rb");
	if (!f)
		return 0;
	if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0 || sz > 2 * 1024 * 1024)
	{
		fclose(f);
		return 0;
	}
	buf = malloc((size_t)sz + 1u);
	if (!buf)
	{
		fclose(f);
		return 0;
	}
	nr = fread(buf, 1, (size_t)sz, f);
	if (nr != (size_t)sz || ferror(f))
	{
		free(buf);
		fclose(f);
		return 0;
	}
	fclose(f);
	of_prof_io_sha256_hex(buf, nr, out_hex);
	free(buf);
	return 1;
}

int of_prof_io_ed25519_verify(uint8_t const sig[64], uint8_t const pubkey[32], void const *msg, size_t len)
{
	if (!sig || !pubkey || !msg)
		return 0;
	return (crypto_ed25519_check(sig, pubkey, (uint8_t const *)msg, len) == 0) ? 1 : 0;
}

int of_prof_io_https_get_to_file(
	char const *url,
	char const *dst_path,
	uint64_t max_bytes,
	char *err,
	size_t err_sz)
{
	if (err && err_sz > 0)
		err[0] = '\0';
	if (!url || !dst_path)
		return 0;
	return update_download(url, dst_path, (unsigned long long)max_bytes, NULL, NULL, err, (int)err_sz);
}

static void pio_param_reset_cur(struct of_profile_param *pm)
{
	pm->cur_int = pm->int_def;
	pm->cur_float = pm->float_def;
	pm->cur_bool = pm->bool_def;
	pm->cur_enum = pm->enum_def;
}

int of_prof_io_parse_buf(char const *data, size_t len, struct openforge_profile *out_prof, char *err, size_t err_sz)
{
	toml_result_t res;
	toml_datum_t sv, meta, params, hmt, sk, hints, st;
	int i;

	if (err && err_sz > 0)
		err[0] = '\0';
	if (!data || !out_prof)
		return 0;

	memset(out_prof, 0, sizeof(*out_prof));
	of_prof_io_sha256_hex(data, len, out_prof->sha256_hex);

	res = toml_parse(data, (int)len);
	if (!res.ok)
	{
		if (err && err_sz > 0)
			snprintf(err, err_sz, "TOML parse error: %s", res.errmsg);
		toml_free(res);
		return 0;
	}

	sv = toml_get(res.toptab, "schema_version");
	if (sv.type != TOML_INT64 || sv.u.int64 != 1)
	{
		if (err && err_sz > 0)
			snprintf(err, err_sz, "missing or unsupported schema_version (expected 1)");
		toml_free(res);
		return 0;
	}
	out_prof->schema_version = (int)sv.u.int64;

	meta = toml_get(res.toptab, "meta");
	if (meta.type != TOML_TABLE)
	{
		if (err && err_sz > 0)
			snprintf(err, err_sz, "missing [meta] table");
		toml_free(res);
		return 0;
	}

	{
		toml_datum_t id_d = toml_get(meta, "id");
		toml_datum_t nm_d = toml_get(meta, "name");
		toml_datum_t au_d = toml_get(meta, "author");
		toml_datum_t vr_d = toml_get(meta, "version");
		toml_datum_t ct_d = toml_get(meta, "category");
		toml_datum_t mv_d = toml_get(meta, "min_openforge_version");
		toml_datum_t vs_d = toml_get(meta, "vanilla_opence_safe");
		toml_datum_t ds_d = toml_get(meta, "description");

		if (id_d.type != TOML_STRING || !id_d.u.s[0] || nm_d.type != TOML_STRING || !nm_d.u.s[0])
		{
			if (err && err_sz > 0)
				snprintf(err, err_sz, "[meta] requires non-empty id and name");
			toml_free(res);
			return 0;
		}
		pio_copy_str(out_prof->id, sizeof(out_prof->id), id_d.u.s);
		pio_copy_str(out_prof->name, sizeof(out_prof->name), nm_d.u.s);
		pio_copy_str(out_prof->author, sizeof(out_prof->author),
			(au_d.type == TOML_STRING && au_d.u.s[0]) ? au_d.u.s : "OpenForge");
		pio_copy_str(out_prof->version, sizeof(out_prof->version),
			(vr_d.type == TOML_STRING && vr_d.u.s[0]) ? vr_d.u.s : "1.0.0");
		pio_copy_str(out_prof->category, sizeof(out_prof->category),
			(ct_d.type == TOML_STRING && ct_d.u.s[0]) ? ct_d.u.s : "arcade");
		pio_copy_str(out_prof->min_openforge_version, sizeof(out_prof->min_openforge_version),
			(mv_d.type == TOML_STRING && mv_d.u.s[0]) ? mv_d.u.s : "1.6.0");
		out_prof->vanilla_opence_safe = (vs_d.type == TOML_BOOLEAN) ? (vs_d.u.boolean ? 1 : 0) : 1;
		pio_copy_str(out_prof->description, sizeof(out_prof->description),
			(ds_d.type == TOML_STRING) ? ds_d.u.s : "");
	}

	params = toml_get(res.toptab, "parameters");
	if (params.type == TOML_ARRAY)
	{
		for (i = 0; i < params.u.arr.size && out_prof->param_count < OF_PROFILE_MAX_PARAMS; i++)
		{
			toml_datum_t pe = params.u.arr.elem[i];
			struct of_profile_param *pm;
			toml_datum_t kd, ld, td, dd, mnd, mxd, std, od;
			if (pe.type != TOML_TABLE)
				continue;
			kd = toml_get(pe, "key");
			if (kd.type != TOML_STRING || !kd.u.s[0])
				continue;
			pm = &out_prof->params[out_prof->param_count++];
			memset(pm, 0, sizeof(*pm));
			pio_copy_str(pm->key, sizeof(pm->key), kd.u.s);
			ld = toml_get(pe, "label");
			pio_copy_str(pm->label, sizeof(pm->label),
				(ld.type == TOML_STRING && ld.u.s[0]) ? ld.u.s : pm->key);
			td = toml_get(pe, "type");
			dd = toml_get(pe, "default");
			mnd = toml_get(pe, "min");
			mxd = toml_get(pe, "max");
			std = toml_get(pe, "step");

			if (td.type == TOML_STRING && _stricmp(td.u.s, "float") == 0)
			{
				pm->type = OF_PPARAM_FLOAT;
				pm->float_min = (mnd.type == TOML_FP64) ? (float)mnd.u.fp64 : ((mnd.type == TOML_INT64) ? (float)mnd.u.int64 : 0.0f);
				pm->float_max = (mxd.type == TOML_FP64) ? (float)mxd.u.fp64 : ((mxd.type == TOML_INT64) ? (float)mxd.u.int64 : 100.0f);
				pm->float_step = (std.type == TOML_FP64) ? (float)std.u.fp64 : ((std.type == TOML_INT64) ? (float)std.u.int64 : 0.5f);
				if (pm->float_step <= 0.0f) pm->float_step = 0.5f;
				pm->float_def = (dd.type == TOML_FP64) ? (float)dd.u.fp64 : ((dd.type == TOML_INT64) ? (float)dd.u.int64 : pm->float_min);
				if (pm->float_max >= pm->float_min)
				{
					if (pm->float_def < pm->float_min) pm->float_def = pm->float_min;
					if (pm->float_def > pm->float_max) pm->float_def = pm->float_max;
				}
			}
			else if (td.type == TOML_STRING && _stricmp(td.u.s, "bool") == 0)
			{
				pm->type = OF_PPARAM_BOOL;
				pm->bool_def = (dd.type == TOML_BOOLEAN) ? (dd.u.boolean ? 1 : 0) : 0;
			}
			else if (td.type == TOML_STRING && _stricmp(td.u.s, "enum") == 0)
			{
				int oi;
				pm->type = OF_PPARAM_ENUM;
				od = toml_get(pe, "options");
				if (od.type == TOML_ARRAY)
				{
					for (oi = 0; oi < od.u.arr.size && pm->enum_count < OF_PROFILE_MAX_ENUM_OPTS; oi++)
					{
						if (od.u.arr.elem[oi].type == TOML_STRING)
							pio_copy_str(pm->enum_opts[pm->enum_count++], 32, od.u.arr.elem[oi].u.s);
					}
				}
				if (dd.type == TOML_INT64)
					pm->enum_def = (int)dd.u.int64;
				else if (dd.type == TOML_STRING)
				{
					for (oi = 0; oi < pm->enum_count; oi++)
					{
						if (_stricmp(pm->enum_opts[oi], dd.u.s) == 0)
						{
							pm->enum_def = oi;
							break;
						}
					}
				}
				if (pm->enum_count > 0 && (pm->enum_def < 0 || pm->enum_def >= pm->enum_count))
					pm->enum_def = 0;
			}
			else
			{
				pm->type = OF_PPARAM_INT;
				pm->int_min = (mnd.type == TOML_INT64) ? (int)mnd.u.int64 : 0;
				pm->int_max = (mxd.type == TOML_INT64) ? (int)mxd.u.int64 : 100;
				pm->int_step = (std.type == TOML_INT64 && std.u.int64 > 0) ? (int)std.u.int64 : 1;
				pm->int_def = (dd.type == TOML_INT64) ? (int)dd.u.int64 : pm->int_min;
				if (pm->int_def < pm->int_min) pm->int_def = pm->int_min;
				if (pm->int_def > pm->int_max) pm->int_def = pm->int_max;
			}
			pio_param_reset_cur(pm);
		}
	}

	hmt = toml_get(res.toptab, "hud_messages");
	if (hmt.type == TOML_TABLE)
	{
		for (i = 0; i < hmt.u.tab.size && out_prof->hmt_count < OF_PROFILE_MAX_HMT; i++)
		{
			if (hmt.u.tab.value[i].type == TOML_STRING && hmt.u.tab.key[i])
			{
				struct of_profile_hmt_msg *hm = &out_prof->hmt_msgs[out_prof->hmt_count++];
				pio_copy_str(hm->key, sizeof(hm->key), hmt.u.tab.key[i]);
				pio_copy_str(hm->text, sizeof(hm->text), hmt.u.tab.value[i].u.s);
			}
		}
	}

	sk = toml_get(res.toptab, "starter_kit");
	if (sk.type == TOML_ARRAY)
	{
		for (i = 0; i < sk.u.arr.size && out_prof->starter_count < OF_PROFILE_MAX_STARTER; i++)
		{
			toml_datum_t se = sk.u.arr.elem[i];
			struct of_profile_starter_item *si;
			toml_datum_t kd, nd, ofd, exd, pmd, tpd;
			int j;
			if (se.type != TOML_TABLE)
				continue;
			si = &out_prof->starters[out_prof->starter_count++];
			memset(si, 0, sizeof(*si));
			kd = toml_get(se, "kind");
			nd = toml_get(se, "name");
			ofd = toml_get(se, "offset");
			exd = toml_get(se, "extents");
			pmd = toml_get(se, "param_int");
			tpd = toml_get(se, "tag_path");
			pio_copy_str(si->kind, sizeof(si->kind), (kd.type == TOML_STRING) ? kd.u.s : "trigger_volume");
			pio_copy_str(si->name, sizeof(si->name), (nd.type == TOML_STRING) ? nd.u.s : "item");
			for (j = 0; j < 3; j++)
			{
				if (ofd.type == TOML_ARRAY && j < ofd.u.arr.size)
				{
					toml_datum_t v = ofd.u.arr.elem[j];
					si->offset[j] = (v.type == TOML_FP64) ? (float)v.u.fp64 : ((v.type == TOML_INT64) ? (float)v.u.int64 : 0.0f);
				}
				if (exd.type == TOML_ARRAY && j < exd.u.arr.size)
				{
					toml_datum_t v = exd.u.arr.elem[j];
					si->extents[j] = (v.type == TOML_FP64) ? (float)v.u.fp64 : ((v.type == TOML_INT64) ? (float)v.u.int64 : 6.0f);
				}
				else
					si->extents[j] = 6.0f;
			}
			si->param_int = (pmd.type == TOML_INT64) ? (int)pmd.u.int64 : 0;
			pio_copy_str(si->tag_path, sizeof(si->tag_path), (tpd.type == TOML_STRING) ? tpd.u.s : "");
		}
	}

	hints = toml_get(res.toptab, "tag_hints");
	if (hints.type == TOML_ARRAY)
	{
		for (i = 0; i < hints.u.arr.size && out_prof->hint_count < OF_PROFILE_MAX_TAG_HINTS; i++)
		{
			toml_datum_t he = hints.u.arr.elem[i];
			struct of_profile_tag_hint *th;
			toml_datum_t gd, pd, rd;
			if (he.type != TOML_TABLE)
				continue;
			th = &out_prof->hints[out_prof->hint_count++];
			memset(th, 0, sizeof(*th));
			gd = toml_get(he, "group");
			pd = toml_get(he, "path");
			rd = toml_get(he, "required");
			pio_copy_str(th->group, sizeof(th->group), (gd.type == TOML_STRING) ? gd.u.s : "weap");
			pio_copy_str(th->path, sizeof(th->path), (pd.type == TOML_STRING) ? pd.u.s : "");
			th->required = (rd.type == TOML_BOOLEAN) ? (rd.u.boolean ? 1 : 0) : 0;
		}
	}

	st = toml_get(res.toptab, "script_template");
	if (st.type == TOML_TABLE)
	{
		toml_datum_t src_d = toml_get(st, "source");
		if (src_d.type == TOML_STRING && src_d.u.str.ptr)
		{
			if ((size_t)src_d.u.str.len >= OF_PROFILE_SCRIPT_CAP)
			{
				if (err && err_sz > 0)
					snprintf(err, err_sz, "script_template.source exceeds %d bytes", OF_PROFILE_SCRIPT_CAP);
				toml_free(res);
				return 0;
			}
			pio_copy_str(out_prof->script_source, sizeof(out_prof->script_source), src_d.u.str.ptr);
		}
	}

	if (!out_prof->script_source[0])
	{
		if (err && err_sz > 0)
			snprintf(err, err_sz, "missing [script_template].source");
		toml_free(res);
		return 0;
	}

	out_prof->valid = 1;
	out_prof->trust = OF_PTRUST_LOCAL;
	toml_free(res);
	return 1;
}

int of_prof_io_parse_file(char const *path, struct openforge_profile *out_prof, char *err, size_t err_sz)
{
	FILE *f;
	long sz;
	char *buf;
	size_t nr;
	int ok;

	if (err && err_sz > 0)
		err[0] = '\0';
	if (!path || !path[0] || !out_prof)
		return 0;

	f = fopen(path, "rb");
	if (!f)
	{
		if (err && err_sz > 0)
			snprintf(err, err_sz, "cannot open %s", path);
		return 0;
	}
	if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) <= 0 || fseek(f, 0, SEEK_SET) != 0 || sz > 512 * 1024)
	{
		fclose(f);
		if (err && err_sz > 0)
			snprintf(err, err_sz, "invalid or oversized .ofprofile");
		return 0;
	}
	buf = (char *)malloc((size_t)sz + 1u);
	if (!buf)
	{
		fclose(f);
		return 0;
	}
	nr = fread(buf, 1, (size_t)sz, f);
	if (nr != (size_t)sz || ferror(f))
	{
		free(buf);
		fclose(f);
		if (err && err_sz > 0)
			snprintf(err, err_sz, "read error in %s", path);
		return 0;
	}
	fclose(f);
	buf[nr] = '\0';

	ok = of_prof_io_parse_buf(buf, nr, out_prof, err, err_sz);
	free(buf);
	if (ok)
		pio_copy_str(out_prof->file_path, sizeof(out_prof->file_path), path);
	return ok;
}

/* Lightweight strict JSON helper for profiles_catalog.json */
static char const *pio_json_skip_ws(char const *p)
{
	while (p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
		p++;
	return p;
}

static char const *pio_json_read_string(char const *p, char *out, size_t out_sz)
{
	size_t wi = 0;
	if (!p || *p != '"')
		return NULL;
	p++;
	while (*p && *p != '"')
	{
		char ch = *p++;
		if (ch == '\\' && *p)
		{
			char esc = *p++;
			if (esc == 'n') ch = '\n';
			else if (esc == 'r') ch = '\r';
			else if (esc == 't') ch = '\t';
			else ch = esc;
		}
		if (out && wi + 1 < out_sz)
			out[wi++] = ch;
	}
	if (out && out_sz > 0)
		out[wi] = '\0';
	return (*p == '"') ? (p + 1) : NULL;
}

static char const *pio_json_skip_val(char const *p)
{
	int depth = 0;
	p = pio_json_skip_ws(p);
	if (!p || !*p)
		return p;
	if (*p == '"')
	{
		char const *np = pio_json_read_string(p, NULL, 0);
		return np ? np : p + strlen(p);
	}
	if (*p == '{' || *p == '[')
	{
		char open_c = *p;
		char close_c = (open_c == '{') ? '}' : ']';
		depth = 1;
		p++;
		while (*p && depth > 0)
		{
			if (*p == '"')
			{
				char const *np = pio_json_read_string(p, NULL, 0);
				if (!np) break;
				p = np;
				continue;
			}
			if (*p == open_c) depth++;
			else if (*p == close_c) depth--;
			p++;
		}
		return p;
	}
	while (*p && *p != ',' && *p != '}' && *p != ']' && !isspace((unsigned char)*p))
		p++;
	return p;
}

int of_prof_io_parse_catalog_json(
	char const *json_str,
	struct openforge_profile_catalog_entry *out_entries,
	int max_entries,
	int *out_count,
	char *out_repo,
	size_t repo_sz)
{
	char const *p = json_str;
	int cnt = 0;

	if (out_count) *out_count = 0;
	if (out_repo && repo_sz > 0) out_repo[0] = '\0';
	if (!json_str || !out_entries || max_entries <= 0)
		return 0;

	p = pio_json_skip_ws(p);
	if (!p || *p != '{')
		return 0;
	p++;

	while (p && *p)
	{
		char top_key[64] = "";
		p = pio_json_skip_ws(p);
		if (!p || *p == '}')
			break;
		if (*p == ',') { p++; continue; }
		if (*p != '"')
			break;
		p = pio_json_read_string(p, top_key, sizeof(top_key));
		if (!p) break;
		p = pio_json_skip_ws(p);
		if (!p || *p != ':') break;
		p = pio_json_skip_ws(p + 1);
		if (!p) break;

		if (strcmp(top_key, "repo") == 0 && *p == '"')
		{
			p = pio_json_read_string(p, out_repo, repo_sz);
			if (!p) break;
		}
		else if (strcmp(top_key, "entries") == 0 && *p == '[')
		{
			p++;
			while (p && *p)
			{
				struct openforge_profile_catalog_entry ce;
				p = pio_json_skip_ws(p);
				if (!p || *p == ']') { if (p) p++; break; }
				if (*p == ',') { p++; continue; }
				if (*p != '{') break;
				memset(&ce, 0, sizeof(ce));
				ce.verified_vanilla = 1;
				p++;
				while (p && *p)
				{
					char k[64] = "";
					p = pio_json_skip_ws(p);
					if (!p || *p == '}') { if (p) p++; break; }
					if (*p == ',') { p++; continue; }
					if (*p != '"') break;
					p = pio_json_read_string(p, k, sizeof(k));
					if (!p) break;
					p = pio_json_skip_ws(p);
					if (!p || *p != ':') break;
					p = pio_json_skip_ws(p + 1);
					if (!p) break;

					if (*p == '"')
					{
						char v[320] = "";
						p = pio_json_read_string(p, v, sizeof(v));
						if (!p) break;
						if (strcmp(k, "id") == 0) pio_copy_str(ce.id, sizeof(ce.id), v);
						else if (strcmp(k, "name") == 0) pio_copy_str(ce.name, sizeof(ce.name), v);
						else if (strcmp(k, "author") == 0) pio_copy_str(ce.author, sizeof(ce.author), v);
						else if (strcmp(k, "version") == 0) pio_copy_str(ce.version, sizeof(ce.version), v);
						else if (strcmp(k, "category") == 0) pio_copy_str(ce.category, sizeof(ce.category), v);
						else if (strcmp(k, "description") == 0) pio_copy_str(ce.description, sizeof(ce.description), v);
						else if (strcmp(k, "sha256") == 0) pio_copy_str(ce.sha256_hex, sizeof(ce.sha256_hex), v);
						else if (strcmp(k, "download_url") == 0) pio_copy_str(ce.download_url, sizeof(ce.download_url), v);
						else if (strcmp(k, "file") == 0) pio_copy_str(ce.file_rel, sizeof(ce.file_rel), v);
					}
					else if (strcmp(k, "verified_vanilla") == 0)
					{
						ce.verified_vanilla = (strncmp(p, "true", 4) == 0) ? 1 : 0;
						p = pio_json_skip_val(p);
					}
					else
					{
						p = pio_json_skip_val(p);
					}
				}
				if (ce.id[0] && ce.name[0] && cnt < max_entries)
					out_entries[cnt++] = ce;
			}
		}
		else
		{
			p = pio_json_skip_val(p);
		}
	}

	if (out_count) *out_count = cnt;
	return 1;
}
