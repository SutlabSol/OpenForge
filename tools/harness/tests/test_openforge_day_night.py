"""Asset-free unit & integration tests for OpenForge 1-Click Dynamic Day/Night Cycle."""

from __future__ import annotations

import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
if str(ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(ROOT / "tools"))

import openforge_pack  # noqa: E402


def _read(rel: str) -> str:
    return (ROOT / rel).read_text(encoding="utf-8", errors="replace")


def _slice_between(src: str, start_marker: str, end_marker: str) -> str:
    s = src.find(start_marker)
    assert s >= 0, f"Missing start marker: {start_marker}"
    e = src.find(end_marker, s)
    assert e >= 0, f"Missing end marker: {end_marker}"
    return src[s:e]


def test_day_night_c_math_lut_antr_hs_ofproj(tmp_path: Path):
    cc = shutil.which("clang") or shutil.which("cc") or shutil.which("gcc")
    if cc is None and Path(r"C:\Program Files\LLVM\bin\clang.exe").is_file():
        cc = r"C:\Program Files\LLVM\bin\clang.exe"
    assert cc is not None, "Need clang/cc/gcc to run Day/Night C harness"

    dn_h = _read("port/openforge/include/openforge_day_night.h")
    dn_c = _read("port/openforge/src/openforge_day_night.c")

    # Extract pure deterministic C sections from the real production source
    dn_h_pure = "\n".join(
        line for line in dn_h.splitlines()
        if not line.strip().startswith("#include ")
    )
    dn_c_consts = _slice_between(dn_c, "#define DN_PI ", "struct forge_byte_buf")
    dn_c_palettes = _slice_between(dn_c, "/* ---------- cycle length & speed presets */", "/* ---------- procedural mesh builder")
    dn_c_ofproj = _slice_between(dn_c, "/* ---------- .ofproj persistence */", "/* ---------- CE v609 baking helpers */")

    c_src = "\n".join([
        "#include <assert.h>",
        "#include <math.h>",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "#include <stdio.h>",
        "#include <stdlib.h>",
        "#include <string.h>",
        dn_h_pure,
        dn_c_consts,
        dn_c_palettes,
        dn_c_ofproj,
        r"""
static float lum_rgba(uint8_t const rgba[4]) {
    return 0.2126f * rgba[0] + 0.7152f * rgba[1] + 0.0722f * rgba[2];
}

int main(void) {
    struct openforge_day_night_state dn, rt;
    int pal, f;
    float d[3], len;
    uint8_t a0[4], a24[4], anight[4], anoon[4];
    uint8_t frames[OF_DN_ANIM_FRAMES * OF_DN_ANIM_FRAME_SIZE];
    uint32_t lut[OF_DN_LUT_W * OF_DN_LUT_H];
    uint32_t mask[OF_DN_MASK_W * OF_DN_MASK_H];
    uint32_t clouds[OF_DN_CLOUD_SZ * OF_DN_CLOUD_SZ];
    uint32_t stars[OF_DN_STAR_SZ * OF_DN_STAR_SZ];
    uint32_t sun_px[OF_DN_DISC_SZ * OF_DN_DISC_SZ];
    uint32_t moon_px[OF_DN_DISC_SZ * OF_DN_DISC_SZ];
    char hsc[4096];
    char proj_line[512];
    FILE *tf;
    int depth = 0;
    size_t i, hsc_len;

    openforge_dn_fill_defaults(&dn);
    assert(dn.cycle_period_sec == 300.0f);
    assert(dn.orbit_tilt_deg == 22.0f);

    /* 1. Cycle length presets include 60s up to 1800s (30 minutes) */
    assert(openforge_dn_cycle_preset_next(1200.0f, 1) == 1800.0f);
    assert(openforge_dn_cycle_preset_next(1800.0f, 1) == 60.0f);
    assert(openforge_dn_cycle_preset_next(60.0f, -1) == 1800.0f);

    /* 2. All 5 Sky-Cycle LUT palettes wrap seamlessly (0h == 24h) and Noon > Night luminance */
    for (pal = 0; pal < OF_DN_PALETTE_COUNT; pal++) {
        openforge_dn_sample_sky_lut(pal, 0.0f, 0.25f, a0);
        openforge_dn_sample_sky_lut(pal, 24.0f, 0.25f, a24);
        assert(abs((int)a0[0] - (int)a24[0]) <= 1);
        assert(abs((int)a0[1] - (int)a24[1]) <= 1);
        assert(abs((int)a0[2] - (int)a24[2]) <= 1);
        assert(a0[3] == 255 && a24[3] == 255);

        openforge_dn_sample_sky_lut(pal, 0.0f, 0.35f, anight);
        openforge_dn_sample_sky_lut(pal, 12.0f, 0.35f, anoon);
        assert(lum_rgba(anoon) > lum_rgba(anight) + 40.0f);

        openforge_dn_build_sky_lut_pixels(pal, lut);
        openforge_dn_build_tod_mask_pixels(pal, mask);
        openforge_dn_build_moon_pixels(pal, moon_px);
    }

    openforge_dn_build_cloud_pixels(clouds);
    openforge_dn_build_star_pixels(stars);
    openforge_dn_build_sun_pixels(sun_px);

    /* 3. Solar orbit math produces unit vectors & sensible elevation over 24h */
    openforge_dn_sun_direction(&dn, 6.0f, d);
    len = sqrtf(d[0]*d[0] + d[1]*d[1] + d[2]*d[2]);
    assert(fabsf(len - 1.0f) < 0.001f);
    assert(fabsf(d[2]) < 0.01f); /* horizon at 06:00 */

    openforge_dn_sun_direction(&dn, 12.0f, d);
    assert(d[2] > 0.85f); /* high zenith at noon */

    openforge_dn_sun_direction(&dn, 0.0f, d);
    assert(d[2] < -0.85f); /* deep below horizon at midnight */

    /* 4. 64-frame uncompressed 8-byte quaternion 'antr' payload integrity + exact Halo matrix4x3 forward match */
    {
        float az_tests[2] = { 90.0f, 45.0f };
        float tilt_tests[2] = { 22.0f, 35.0f };
        int ti;
        for (ti = 0; ti < 2; ti++) {
            struct openforge_day_night_state tdn = dn;
            float prev_q[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
            tdn.start_time_hours = 6.0f;
            tdn.orbit_azimuth_deg = az_tests[ti];
            tdn.orbit_tilt_deg = tilt_tests[ti];
            memset(frames, 0, sizeof(frames));
            openforge_dn_build_orbit_antr_frames(&tdn, OF_DN_ANIM_FRAMES, frames);
            for (f = 0; f < OF_DN_ANIM_FRAMES; f++) {
                float hour = 6.0f + ((float)f / (float)OF_DN_ANIM_FRAMES) * 24.0f;
                float exp_d[3], qx, qy, qz, qw, scale, y2, z2, xy, xz, wy, wz, fx, fy, fz;
                uint8_t const *qp0 = frames + (size_t)f * OF_DN_ANIM_FRAME_SIZE;
                uint8_t const *qp1 = qp0 + 8u;
                int16_t qi0 = (int16_t)(qp0[0] | (qp0[1] << 8));
                int16_t qj0 = (int16_t)(qp0[2] | (qp0[3] << 8));
                int16_t qk0 = (int16_t)(qp0[4] | (qp0[5] << 8));
                int16_t qw0 = (int16_t)(qp0[6] | (qp0[7] << 8));
                int16_t qi1 = (int16_t)(qp1[0] | (qp1[1] << 8));
                int16_t qj1 = (int16_t)(qp1[2] | (qp1[3] << 8));
                int16_t qk1 = (int16_t)(qp1[4] | (qp1[5] << 8));
                int16_t qw1 = (int16_t)(qp1[6] | (qp1[7] << 8));
                float qlen1 = sqrtf(
                    ((float)qi1 / 32767.0f) * ((float)qi1 / 32767.0f) +
                    ((float)qj1 / 32767.0f) * ((float)qj1 / 32767.0f) +
                    ((float)qk1 / 32767.0f) * ((float)qk1 / 32767.0f) +
                    ((float)qw1 / 32767.0f) * ((float)qw1 / 32767.0f));
                assert(fabsf(qlen1 - 1.0f) < 0.01f);

                qx = (float)qi0 / 32767.0f;
                qy = (float)qj0 / 32767.0f;
                qz = (float)qk0 / 32767.0f;
                qw = (float)qw0 / 32767.0f;
                scale = qx*qx + qy*qy + qz*qz + qw*qw;
                assert(fabsf(sqrtf(scale) - 1.0f) < 0.01f);
                if (f > 0) {
                    float qdot = qx*prev_q[0] + qy*prev_q[1] + qz*prev_q[2] + qw*prev_q[3];
                    assert(qdot >= -0.001f); /* smooth SLERP continuity */
                }
                prev_q[0] = qx; prev_q[1] = qy; prev_q[2] = qz; prev_q[3] = qw;

                /* EXACT Halo CE matrix4x3_rotation_from_quaternion() forward column */
                scale = 2.0f / scale;
                y2 = scale * qy; z2 = scale * qz;
                xy = qx * y2; xz = qx * z2; wy = qw * y2; wz = qw * z2;
                fx = 1.0f - (qy * y2 + qz * z2);
                fy = xy - wz;
                fz = xz + wy;

                openforge_dn_sun_direction(&tdn, hour, exp_d);
                assert(fabsf(fx - exp_d[0]) < 0.003f);
                assert(fabsf(fy - exp_d[1]) < 0.003f);
                assert(fabsf(fz - exp_d[2]) < 0.003f);
                if (f == 0) assert(fabsf(fz) < 0.01f);       /* 06:00 sunrise on horizon */
                if (f == 16) assert(fz > 0.80f);             /* 12:00 high overhead */
                if (f == 32) assert(fabsf(fz) < 0.01f);      /* 18:00 sunset opposite horizon */
                if (f == 48) assert(fz < -0.80f);            /* 00:00 sun nadir, moon overhead */
            }
        }
    }

    /* 5. .ofproj ENV_DAYNIGHT| round-trip (including 30-min 1800s cycle) */
    dn.enabled = 1;
    dn.mode = OF_DN_MODE_MOVING_SUN_KEEP_SKY;
    dn.palette = OF_DN_PALETTE_ARCTIC_TWILIGHT;
    dn.cycle_period_sec = 1800.0f;
    dn.start_time_hours = 17.5f;
    dn.orbit_azimuth_deg = 120.0f;
    dn.orbit_tilt_deg = 35.0f;
    dn.dynamic_sun_light = 1;
    dn.dynamic_light_intensity = 1.4f;
    dn.auto_twilight_lightmap = 0;
    dn.screen_mood_tint = OF_DN_MOOD_CINEMATIC;
    dn.auto_night_lamps = 0;
    dn.sky_extras = OF_DN_EXTRAS_NO_CLOUDS;
    dn.preview_speed_idx = 3;

    tf = tmpfile();
    assert(tf != NULL);
    openforge_dn_write_ofproj(tf, &dn);
    rewind(tf);
    assert(fgets(proj_line, sizeof(proj_line), tf) != NULL);
    fclose(tf);

    openforge_dn_fill_defaults(&rt);
    assert(openforge_dn_parse_ofproj_line(proj_line, &rt) == 1);
    assert(rt.enabled == 1);
    assert(rt.mode == OF_DN_MODE_MOVING_SUN_KEEP_SKY);
    assert(rt.palette == OF_DN_PALETTE_ARCTIC_TWILIGHT);
    assert(fabsf(rt.cycle_period_sec - 1800.0f) < 0.5f);
    assert(fabsf(rt.start_time_hours - 17.5f) < 0.05f);
    assert(fabsf(rt.orbit_tilt_deg - 35.0f) < 0.5f);
    assert(rt.screen_mood_tint == OF_DN_MOOD_CINEMATIC);
    assert(rt.sky_extras == OF_DN_EXTRAS_NO_CLOUDS);
    assert(rt.preview_speed_idx == 3);

    /* 6. Horizon LUT mapping: at sunset (17.75h), v=0.50 is bright warm orange, v=0.0 is dark zenith, v=0.85 is dark nadir */
    {
        uint8_t s_zen[4], s_hor[4], s_nad[4];
        openforge_dn_sample_sky_lut(OF_DN_PALETTE_HALO_RING, 17.75f, 0.0f, s_zen);
        openforge_dn_sample_sky_lut(OF_DN_PALETTE_HALO_RING, 17.75f, 0.50f, s_hor);
        openforge_dn_sample_sky_lut(OF_DN_PALETTE_HALO_RING, 17.75f, 0.85f, s_nad);
        assert(s_hor[0] > 220);
        assert(s_zen[0] < 60);
        assert(s_nad[0] < 80);
    }

    /* 6b. Dynamic outdoor fog sampler across all 5 palettes and dawn/noon/dusk/midnight */
    {
        float f_noon[3], f_mid[3], f_dawn[3], f_dusk[3];
        float d_noon, d_mid, d_dawn, d_dusk;
        float s_noon, s_mid, o_noon, o_mid;
        float b_mid[3], a_mid[3];
        for (pal = 0; pal < OF_DN_PALETTE_COUNT; pal++) {
            openforge_dn_sample_fog(pal, 12.0f, f_noon, &d_noon, &s_noon, &o_noon);
            openforge_dn_sample_fog(pal, 0.0f, f_mid, &d_mid, &s_mid, &o_mid);
            openforge_dn_sample_fog(pal, 6.5f, f_dawn, &d_dawn, NULL, NULL);
            openforge_dn_sample_fog(pal, 18.0f, f_dusk, &d_dusk, NULL, NULL);
            assert(f_noon[0] >= 0.0f && f_noon[0] <= 1.0f && f_noon[1] >= 0.0f && f_noon[1] <= 1.0f && f_noon[2] >= 0.0f && f_noon[2] <= 1.0f);
            assert(f_mid[0] >= 0.0f && f_mid[0] <= 1.0f && f_mid[1] >= 0.0f && f_mid[1] <= 1.0f && f_mid[2] >= 0.0f && f_mid[2] <= 1.0f);
            assert(d_noon >= 0.15f && d_noon <= 0.70f && d_mid >= 0.15f && d_mid <= 0.70f);
            assert(d_dawn >= 0.15f && d_dawn <= 0.70f && d_dusk >= 0.15f && d_dusk <= 0.70f);
            assert(s_noon < o_noon && s_mid < o_mid);
            assert((f_noon[0] + f_noon[1] + f_noon[2]) > (f_mid[0] + f_mid[1] + f_mid[2]));
            assert(d_mid > d_noon);
        }
        openforge_dn_sample_fog(OF_DN_PALETTE_BLOOD_MOON, 0.0f, b_mid, NULL, NULL, NULL);
        openforge_dn_sample_fog(OF_DN_PALETTE_ARCTIC_TWILIGHT, 0.0f, a_mid, NULL, NULL, NULL);
        assert(b_mid[0] > a_mid[0] + 0.05f);
    }

    /* 7. lighting_style round-trip + legacy 14-field fallback */
    dn.lighting_style = OF_DN_LIGHT_TWILIGHT_BALANCED;
    dn.dynamic_sun_light = 1;
    tf = tmpfile();
    assert(tf != NULL);
    openforge_dn_write_ofproj(tf, &dn);
    rewind(tf);
    assert(fgets(proj_line, sizeof(proj_line), tf) != NULL);
    fclose(tf);
    openforge_dn_fill_defaults(&rt);
    assert(openforge_dn_parse_ofproj_line(proj_line, &rt) == 1);
    assert(rt.lighting_style == OF_DN_LIGHT_TWILIGHT_BALANCED);
    assert(rt.dynamic_sun_light == 1);

    openforge_dn_fill_defaults(&rt);
    assert(openforge_dn_parse_ofproj_line("ENV_DAYNIGHT|1|0|0|300.0|6.50|90.0|22.0|0|1.00|1|1|1|0|2\n", &rt) == 1);
    assert(rt.lighting_style == OF_DN_LIGHT_SKY_ONLY);

    /* 8. Generated vanilla HaloScript has balanced parens, sun/moon power loop, and no denied commands */
    assert(openforge_dn_needs_hs(&dn) == 1);
    hsc_len = openforge_dn_generate_hs(&dn, hsc, sizeof(hsc));
    assert(hsc_len > 64);
    for (i = 0; i < hsc_len; i++) {
        if (hsc[i] == '(') depth++;
        else if (hsc[i] == ')') depth--;
        assert(depth >= 0);
    }
    assert(depth == 0);
    assert(strstr(hsc, "device_group_set of_dn_cycle_grp 1.0") != NULL);
    assert(strstr(hsc, "of_dn_sun_pwr_grp") != NULL);
    assert(strstr(hsc, "cinematic_screen_effect_set_filter") != NULL);
    assert(strstr(hsc, "cheat_") == NULL);
    assert(strstr(hsc, "debug_") == NULL);
    assert(strstr(hsc, "sv_end_game") == NULL);

    printf("DAY_NIGHT_HARNESS_PASS\n");
    return 0;
}
""",
    ])

    c_file = tmp_path / "dn_harness.c"
    exe_file = tmp_path / ("dn_harness.exe" if sys.platform == "win32" else "dn_harness")
    c_file.write_text(c_src, encoding="utf-8")

    cmd = [cc, "-std=gnu89", "-Wall", "-Wextra", "-O2", str(c_file), "-o", str(exe_file)]
    if sys.platform != "win32":
        cmd.append("-lm")
    res = subprocess.run(cmd, capture_output=True, text=True)
    assert res.returncode == 0, f"Compile failed:\n{res.stderr}\n{res.stdout}"
    run_res = subprocess.run([str(exe_file)], capture_output=True, text=True)
    assert run_res.returncode == 0, f"Harness failed:\n{run_res.stderr}\n{run_res.stdout}"
    assert "DAY_NIGHT_HARNESS_PASS" in run_res.stdout


def test_openforge_pack_inspects_env_daynight(tmp_path: Path):
    proj = tmp_path / "dn_test.ofproj"
    proj.write_text(
        "\n".join([
            "base=maps/bloodgulch.map",
            "map=dn_test",
            "ENV_DAYNIGHT|1|0|0|1800.0|6.50|90.0|22.0|1|1.00|1|1|1|0|2",
            "",
        ]),
        encoding="utf-8",
    )
    info = openforge_pack.inspect_ofproj_file(proj)
    assert info["base_map"] == "maps/bloodgulch.map"
    assert info["output_map"] == "dn_test"
    assert info["day_night_cycle"] is True
    assert abs(info["day_night_period_sec"] - 1800.0) < 0.01
