/*
 * WIN32_OPENFORGE_FABERLIVE.C
 *
 * FaberOnline v3.0.0 Lite SDK lifecycle bridge + signed asynchronous telemetry
 * uploader for OpenForge (game_id: "openforge").
 * - Standalone: loads FaberOnlineLite.dll on demand via faber_lite_loader.{h,c}
 *   (100% offline-safe when signed out or when FaberOnlineLite.dll is absent).
 * - FaberOnline-managed (HALO_FABERLIVE_OVERLAY=1): keeps Lite DLL dormant,
 *   forwards [Alt+F1] / Guide events to FaberOnline's host overlay event, and
 *   uploads signed telemetry when HALO_FABER_IDENTITY_FILE is provided.
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "openforge_faberlive.h"
#include "openforge_version.h"
#include "faber_lite_loader.h"
#include "sha256.h"

#ifndef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
#define WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3 0x00002000
#endif

extern void platform_log(const char *format, ...);
extern void p2p_ed25519_public(const unsigned char seed[32], unsigned char ed25519_public[32], unsigned char x25519_public[32]);
extern void p2p_ed25519_sign(const unsigned char seed[32], const unsigned char public_key[32], const void *message, int length, unsigned char signature[64]);

static int s_fl_initialized = 0;

static void of_fl_on_toast(const char *msg)
{
	if (msg && msg[0])
		platform_log("faberonline: %s", msg);
}

static void of_fl_on_cosmetics_updated(void)
{
	platform_log("faberonline: cosmetics cache updated");
}

void openforge_faberlive_init(void)
{
	struct fl_host_callbacks cb;

	if (s_fl_initialized)
		return;
	s_fl_initialized = 1;
	memset(&cb, 0, sizeof(cb));
	cb.on_toast = of_fl_on_toast;
	cb.on_cosmetics_updated = of_fl_on_cosmetics_updated;
	if (fl_loader_init(&cb, "openforge", OPENFORGE_VERSION_STRING))
	{
		if (fl_loader_is_hub_managed())
			platform_log("faberonline: hub overlay mode active (HALO_FABERLIVE_OVERLAY=1, Lite DLL dormant)");
		else
			platform_log("faberonline: FaberOnlineLite.dll ready (game_id=openforge, ver=%s)", OPENFORGE_VERSION_STRING);
	}
	else
	{
		platform_log("faberonline: offline standalone mode (FaberOnlineLite.dll absent or unconfigured)");
	}
	atexit(openforge_faberlive_shutdown);
}

void openforge_faberlive_poll(void)
{
	if (!s_fl_initialized)
		return;
	fl_loader_poll();
}

void openforge_faberlive_shutdown(void)
{
	if (!s_fl_initialized)
		return;
	s_fl_initialized = 0;
	fl_loader_shutdown();
}

int openforge_faberlive_open_guide(int initial_tab)
{
	if (!s_fl_initialized)
		openforge_faberlive_init();
	return fl_loader_open_guide(initial_tab);
}

int openforge_faberlive_open_auth(void)
{
	if (!s_fl_initialized)
		openforge_faberlive_init();
	return fl_loader_open_auth(0);
}

int openforge_faberlive_get_gamertag(char *out_buf, size_t cap)
{
	struct fl_profile_view prof;

	if (out_buf && cap > 0)
		out_buf[0] = '\0';
	if (!out_buf || cap == 0 || !s_fl_initialized || fl_loader_is_hub_managed() || !fl_loader_is_ready())
		return 0;
	if (fl_loader_get_profile(&prof) && prof.signed_in && !prof.offline && prof.gamertag[0])
	{
		snprintf(out_buf, cap, "%s", prof.gamertag);
		return 1;
	}
	return 0;
}

int openforge_faberlive_generate_device_code(char *out_code, size_t cap)
{
	char err[128];

	if (out_code && cap > 0)
		out_code[0] = '\0';
	if (!s_fl_initialized)
		openforge_faberlive_init();
	if (!fl_loader_is_ready())
		return 0;
	return fl_loader_generate_device_code(out_code, cap, err, sizeof(err));
}

static void of_sha256(const void *data, size_t len, unsigned char out[32])
{
	struct sha256 ctx;
	sha256_begin(&ctx);
	if (data && len > 0)
		sha256_add(&ctx, data, (int)len);
	sha256_end(&ctx, out);
}

static void of_hmac_sha256(const void *key, size_t klen, const void *data, size_t dlen, unsigned char out[32])
{
	unsigned char kp[64], ip[64], op[64], inner[32];
	struct sha256 ctx;
	size_t i;

	memset(kp, 0, sizeof(kp));
	if (key && klen > 64)
		of_sha256(key, klen, kp);
	else if (key && klen > 0)
		memcpy(kp, key, klen);
	for (i = 0; i < 64; i++)
	{
		ip[i] = (unsigned char)(kp[i] ^ 0x36u);
		op[i] = (unsigned char)(kp[i] ^ 0x5cu);
	}
	sha256_begin(&ctx);
	sha256_add(&ctx, ip, 64);
	if (data && dlen > 0)
		sha256_add(&ctx, data, (int)dlen);
	sha256_end(&ctx, inner);

	sha256_begin(&ctx);
	sha256_add(&ctx, op, 64);
	sha256_add(&ctx, inner, 32);
	sha256_end(&ctx, out);
}

static void of_to_hex(const unsigned char *in, size_t n, char *out)
{
	static char const hex[] = "0123456789abcdef";
	size_t i;
	for (i = 0; i < n; i++)
	{
		out[i * 2] = hex[(in[i] >> 4) & 0xF];
		out[i * 2 + 1] = hex[in[i] & 0xF];
	}
	out[n * 2] = '\0';
}

static int of_load_identity(char *out_id, size_t id_sz, char *out_key, size_t key_sz)
{
	char path[512];
	char const *env_id = getenv("HALO_FABER_IDENTITY_FILE");
	char raw_id[32] = "", raw_key[64] = "";
	FILE *fp;

	if (!out_id || !out_key || id_sz < 17 || key_sz < 33)
		return 0;
	out_id[0] = '\0';
	out_key[0] = '\0';
	if (env_id && env_id[0])
		snprintf(path, sizeof(path), "%s", env_id);
	else if (GetFileAttributesA("..\\..\\FaberLive_data\\device_identity.txt") != INVALID_FILE_ATTRIBUTES)
		snprintf(path, sizeof(path), "..\\..\\FaberLive_data\\device_identity.txt");
	else
		snprintf(path, sizeof(path), "OpenForge\\device_identity.txt");

	fp = fopen(path, "r");
	if (!fp)
		return 0;
	if (fscanf(fp, "%16[^:\r\n]:%32[^\r\n]", raw_id, raw_key) == 2 &&
		strlen(raw_id) >= 8 && strlen(raw_id) < id_sz &&
		strlen(raw_key) >= 16 && strlen(raw_key) < key_sz)
	{
		snprintf(out_id, id_sz, "%s", raw_id);
		snprintf(out_key, key_sz, "%s", raw_key);
		fclose(fp);
		return 1;
	}
	fclose(fp);
	return 0;
}

struct of_tel_job
{
	char body[1024];
	char pid[24];
	char key[40];
};

static DWORD WINAPI of_tel_thread(LPVOID lp)
{
	struct of_tel_job *job = (struct of_tel_job *)lp;
	unsigned char body_hash[32], ed_seed[32], ed_pub[32], x_tmp[32], ed_sig[64], sig_raw[32];
	unsigned char enroll_raw[32];
	char preimage[96], enroll_hex[65], pub_hex[65], body_hex[65], sig_hex[65], ed_sig_hex[129];
	char canonical[512], headers_a[1024];
	wchar_t headers_w[1024], ua_w[64];
	char ua_a[64];
	HINTERNET hSess = NULL, hConn = NULL, hReq = NULL;
	long ts = (long)time(NULL);
	size_t i;

	if (!job)
		return 0;

	snprintf(preimage, sizeof(preimage), "faber_auth_v1:%s", job->key);
	of_sha256(preimage, strlen(preimage), enroll_raw);
	of_to_hex(enroll_raw, 32, enroll_hex);

	snprintf(preimage, sizeof(preimage), "faber_ed25519_v1:%s", job->key);
	of_sha256(preimage, strlen(preimage), ed_seed);
	p2p_ed25519_public(ed_seed, ed_pub, x_tmp);
	memset(x_tmp, 0, sizeof(x_tmp));
	of_to_hex(ed_pub, 32, pub_hex);

	of_sha256(job->body, strlen(job->body), body_hash);
	of_to_hex(body_hash, 32, body_hex);

	snprintf(canonical, sizeof(canonical), "POST\n/api/stats\n%ld\n%s\n%s", ts, job->pid, body_hex);
	of_hmac_sha256(enroll_hex, strlen(enroll_hex), canonical, strlen(canonical), sig_raw);
	of_to_hex(sig_raw, 32, sig_hex);
	p2p_ed25519_sign(ed_seed, ed_pub, canonical, (int)strlen(canonical), ed_sig);
	memset(ed_seed, 0, sizeof(ed_seed));
	of_to_hex(ed_sig, 64, ed_sig_hex);

	snprintf(headers_a, sizeof(headers_a),
		"Content-Type: application/json; charset=utf-8\r\n"
		"X-Faber-Player: %s\r\n"
		"X-Faber-Ts: %ld\r\n"
		"X-Faber-Enroll: %s\r\n"
		"X-Faber-Sig: %s\r\n"
		"X-Faber-PubKey: ed25519:%s\r\n"
		"X-Faber-EdSig: %s\r\n",
		job->pid, ts, enroll_hex, sig_hex, pub_hex, ed_sig_hex);
	for (i = 0; headers_a[i] && i + 1 < 1024; i++)
		headers_w[i] = (wchar_t)(unsigned char)headers_a[i];
	headers_w[i] = 0;

	snprintf(ua_a, sizeof(ua_a), "OpenForge/%s", OPENFORGE_VERSION_STRING);
	for (i = 0; ua_a[i] && i + 1 < 64; i++)
		ua_w[i] = (wchar_t)(unsigned char)ua_a[i];
	ua_w[i] = 0;

	hSess = WinHttpOpen(ua_w, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
	if (hSess)
	{
		DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
		if (!WinHttpSetOption(hSess, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols)))
		{
			protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
			WinHttpSetOption(hSess, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
		}
		WinHttpSetTimeouts(hSess, 4000, 4000, 4000, 4000);
		hConn = WinHttpConnect(hSess, L"halostats.cc", INTERNET_DEFAULT_HTTPS_PORT, 0);
		if (hConn)
		{
			hReq = WinHttpOpenRequest(hConn, L"POST", L"/api/stats", NULL, WINHTTP_NO_REFERER,
				WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
			if (hReq)
			{
				WinHttpSendRequest(hReq, headers_w, (DWORD)-1L,
					(LPVOID)job->body, (DWORD)strlen(job->body), (DWORD)strlen(job->body), 0);
				WinHttpReceiveResponse(hReq, NULL);
				WinHttpCloseHandle(hReq);
			}
			WinHttpCloseHandle(hConn);
		}
		WinHttpCloseHandle(hSess);
	}
	free(job);
	return 0;
}

static void of_sanitize_json_str(char const *src, char const *fallback, char *out, size_t cap)
{
	size_t i, j = 0;

	if (!src || !src[0])
		src = fallback;
	for (i = 0; src[i] && j + 1 < cap; i++)
	{
		unsigned char c = (unsigned char)src[i];
		out[j++] = (c >= 32 && c != '"' && c != '\\') ? (char)c : '_';
	}
	out[j] = '\0';
}

void openforge_faberlive_record_event(char const *event_type, char const *detail, int objects_count)
{
	char pid[24] = "", key[40] = "";
	struct of_tel_job *job;
	char clean_ev[48], clean_det[96];
	HANDLE th;

	of_sanitize_json_str(event_type, "map_saved", clean_ev, sizeof(clean_ev));
	of_sanitize_json_str(detail, "studio", clean_det, sizeof(clean_det));

	/* Standalone Lite DLL mode: delegate directly to FaberOnlineLite.dll when signed in */
	if (s_fl_initialized && fl_loader_is_ready())
	{
		struct fl_profile_view prof;
		char json_buf[512];
		if (fl_loader_get_profile(&prof) && prof.signed_in && !prof.offline && prof.player_id[0])
		{
			snprintf(json_buf, sizeof(json_buf),
				"{\"game_id\":\"openforge\",\"player_id\":\"%s\",\"event\":\"%s\",\"detail\":\"%s\",\"objects_placed\":%d}",
				prof.player_id, clean_ev, clean_det, objects_count);
			fl_loader_submit_stats(json_buf);
		}
		return;
	}

	/* Hub-managed (HALO_FABERLIVE_OVERLAY=1) or standalone identity-file fallback */
	if (!of_load_identity(pid, sizeof(pid), key, sizeof(key)))
		return;

	job = (struct of_tel_job *)calloc(1, sizeof(*job));
	if (!job)
		return;
	snprintf(job->pid, sizeof(job->pid), "%s", pid);
	snprintf(job->key, sizeof(job->key), "%s", key);
	snprintf(job->body, sizeof(job->body),
		"{\"game_id\":\"openforge\",\"player_id\":\"%s\",\"event\":\"%s\",\"detail\":\"%s\",\"objects_placed\":%d}",
		pid, clean_ev, clean_det, objects_count);

	th = CreateThread(NULL, 0, of_tel_thread, job, 0, NULL);
	if (th)
		CloseHandle(th);
	else
		free(job);
}
