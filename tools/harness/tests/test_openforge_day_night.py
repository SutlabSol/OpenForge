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

    /* 7b. 8-row tod_mask cross-fade curves (Rows 4/5/6) */
    {
        uint32_t m8[OF_DN_MASK_W * OF_DN_MASK_H];
        uint32_t p_noon, p_mid, p_dusk, n_noon, n_mid, a_mid;
        assert(OF_DN_MASK_H == 8);
        openforge_dn_build_tod_mask_pixels(OF_DN_PALETTE_HALO_RING, m8);
        p_noon = m8[4 * OF_DN_MASK_W + 128]; /* 12:00 */
        p_mid  = m8[4 * OF_DN_MASK_W + 0];   /* 00:00 */
        p_dusk = m8[4 * OF_DN_MASK_W + 190]; /* ~17:49 dusk */
        n_noon = m8[5 * OF_DN_MASK_W + 128];
        n_mid  = m8[5 * OF_DN_MASK_W + 0];
        a_mid  = m8[6 * OF_DN_MASK_W + 0];
        assert((p_noon >> 24) == 255u && (n_noon >> 24) == 0u);
        assert((p_mid >> 24) == 0u && (n_mid >> 24) == 255u);
        assert((a_mid & 0x00FFFFFFu) == 0u); /* additive day sky fades to black at midnight */
        assert((p_dusk >> 24) > 20u && (p_dusk >> 24) < 235u);
    }

    /* 7c. openforge_dn_euler_to_halo_quat exact basis vectors + dual antr (locked & spin) */
    {
        float q[4], qlen, sc, fx, fy, fz;
        uint8_t dframes[OF_DN_ANIM_FRAMES * OF_DN_DUAL_ANIM_FRAME_SIZE_SPIN];
        float prev_n[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
        openforge_dn_euler_to_halo_quat(0.0f, 0.0f, 0.0f, q);
        assert(fabsf(q[0]) < 0.001f && fabsf(q[1]) < 0.001f && fabsf(q[2]) < 0.001f && fabsf(q[3] - 1.0f) < 0.001f);

        openforge_dn_euler_to_halo_quat(90.0f, 0.0f, 0.0f, q);
        qlen = sqrtf(q[0]*q[0] + q[1]*q[1] + q[2]*q[2] + q[3]*q[3]);
        assert(fabsf(qlen - 1.0f) < 0.001f);
        sc = 2.0f / (q[0]*q[0] + q[1]*q[1] + q[2]*q[2] + q[3]*q[3]);
        fx = 1.0f - (q[1]*(sc*q[1]) + q[2]*(sc*q[2]));
        fy = q[0]*(sc*q[1]) - q[3]*(sc*q[2]);
        fz = q[0]*(sc*q[2]) + q[3]*(sc*q[1]);
        assert(fabsf(fx) < 0.005f && fabsf(fy - 1.0f) < 0.005f && fabsf(fz) < 0.005f);

        openforge_dn_euler_to_halo_quat(0.0f, -90.0f, 0.0f, q);
        sc = 2.0f / (q[0]*q[0] + q[1]*q[1] + q[2]*q[2] + q[3]*q[3]);
        fz = q[0]*(sc*q[2]) + q[3]*(sc*q[1]);
        assert(fabsf(fz - 1.0f) < 0.005f);

        dn.night_sky_yaw_deg = 30.0f;
        dn.night_sky_pitch_deg = 15.0f;
        dn.night_sky_roll_deg = -10.0f;
        dn.night_sky_spin = 0;
        memset(dframes, 0, sizeof(dframes));
        openforge_dn_build_dual_antr_frames(&dn, OF_DN_ANIM_FRAMES, dframes);
        dn.night_sky_spin = 1;
        memset(dframes, 0, sizeof(dframes));
        openforge_dn_build_dual_antr_frames(&dn, OF_DN_ANIM_FRAMES, dframes);
        for (f = 0; f < OF_DN_ANIM_FRAMES; f++) {
            uint8_t const *qp = dframes + (size_t)f * OF_DN_DUAL_ANIM_FRAME_SIZE_SPIN;
            float nq[4];
            nq[0] = (float)(int16_t)(qp[0] | (qp[1] << 8)) / 32767.0f;
            nq[1] = (float)(int16_t)(qp[2] | (qp[3] << 8)) / 32767.0f;
            nq[2] = (float)(int16_t)(qp[4] | (qp[5] << 8)) / 32767.0f;
            nq[3] = (float)(int16_t)(qp[6] | (qp[7] << 8)) / 32767.0f;
            qlen = sqrtf(nq[0]*nq[0] + nq[1]*nq[1] + nq[2]*nq[2] + nq[3]*nq[3]);
            assert(fabsf(qlen - 1.0f) < 0.01f);
            if (f > 0) assert(nq[0]*prev_n[0] + nq[1]*prev_n[1] + nq[2]*prev_n[2] + nq[3]*prev_n[3] >= -0.001f);
            memcpy(prev_n, nq, sizeof(prev_n));
        }
    }

    /* 7d. Two-line .ofproj round-trip for DUAL_SKY_BLEND (empty & populated donor paths) */
    {
        char line1[512], line2[512];
        openforge_dn_fill_defaults(&dn);
        dn.enabled = 1;
        dn.mode = OF_DN_MODE_DUAL_SKY_BLEND;
        strcpy(dn.night_sky_tag_path, "levels\\a10\\space sky");
        strcpy(dn.night_sky_source_map, "maps/a10.map");
        dn.day_sky_yaw_deg = 45.0f;
        dn.day_sky_pitch_deg = -10.0f;
        dn.day_sky_roll_deg = 5.0f;
        dn.night_sky_yaw_deg = -120.0f;
        dn.night_sky_pitch_deg = 15.0f;
        dn.night_sky_roll_deg = -25.0f;
        dn.night_sky_spin = 1;
        tf = tmpfile();
        assert(tf != NULL);
        openforge_dn_write_ofproj(tf, &dn);
        rewind(tf);
        assert(fgets(line1, sizeof(line1), tf) != NULL);
        assert(fgets(line2, sizeof(line2), tf) != NULL);
        fclose(tf);

        openforge_dn_fill_defaults(&rt);
        assert(openforge_dn_parse_ofproj_line(line1, &rt) == 1);
        assert(openforge_dn_parse_ofproj_line(line2, &rt) == 1);
        assert(rt.mode == OF_DN_MODE_DUAL_SKY_BLEND);
        assert(strcmp(rt.night_sky_tag_path, "levels\\a10\\space sky") == 0);
        assert(strcmp(rt.night_sky_source_map, "maps/a10.map") == 0);
        assert(fabsf(rt.day_sky_yaw_deg - 45.0f) < 0.2f);
        assert(fabsf(rt.night_sky_yaw_deg + 120.0f) < 0.2f);
        assert(fabsf(rt.night_sky_pitch_deg - 15.0f) < 0.2f);
        assert(rt.night_sky_spin == 1);

        /* Empty paths between pipes must parse safely */
        openforge_dn_fill_defaults(&rt);
        assert(openforge_dn_parse_ofproj_line("ENV_DAYNIGHT_SKIES|||10.0|0.0|0.0|-20.0|5.0|0.0|0\n", &rt) == 1);
        assert(rt.night_sky_tag_path[0] == '\0' && rt.night_sky_source_map[0] == '\0');
        assert(fabsf(rt.day_sky_yaw_deg - 10.0f) < 0.2f && fabsf(rt.night_sky_yaw_deg + 20.0f) < 0.2f);
    }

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


def test_day_night_sky_inverse_matrices_slide_scale_and_marker_order():
    dn_c = _read("port/openforge/src/openforge_day_night.c")
    shaders_c = _read("source/shaders/shaders.c")
    hooks_c = _read("port/openforge/src/openforge_hooks.c")

    # 1. Exact _periodic_function_slide 0.7x speed compensation math
    assert "#define DN_SLIDE_PERIOD_SCALE 0.7f" in dn_c
    slide_scale = 0.7
    for period in (60.0, 300.0, 1800.0):
        start_h = 6.5
        start_phase = (start_h / 24.0) * period
        slide_period = period * slide_scale
        for t in (0.0, period * 0.25, period * 0.5, period):
            u_slide = ((start_phase + t) / slide_period) * slide_scale
            u_expected = (start_h / 24.0) + (t / period)
            assert abs(u_slide - u_expected) < 1e-6

    # 2. All procedural live & baked mod2 nodes initialize runtime_default_inverse_matrix to identity
    assert "dn_set_identity_matrix4x3(&nodes[0].runtime_default_inverse_matrix);" in dn_c
    assert "dn_set_identity_matrix4x3(&nodes[1].runtime_default_inverse_matrix);" in dn_c
    assert "dn_set_identity_matrix4x3(&nodes[2].runtime_default_inverse_matrix);" in dn_c
    assert "dn_set_identity_matrix4x3(&nodes[old_n].runtime_default_inverse_matrix);" in dn_c
    assert dn_c.count("dn_write_ce_node_identity_inv(") >= 6

    # 3. Cloud tint samples tod_mask row 1 (v=0.1875f in 8-row mask) with drift periods below preview override threshold
    assert "34.0f, 0.0f, 39.0f, 0, s_live.h_mask_bitm, slide_period, start_phase_sec, 0.1875f" in dn_c
    assert "34.0f, 0.0f, 39.0f, 0, mask_idx, slide_period, start_phase_sec, 0.1875f" in dn_c
    assert "u_period >= 40.0f" in shaders_c

    # 4. Sun/Moon rig markers stored alphabetically ("moon_light" before "sun_light") for binary search
    rig_fn = _slice_between(dn_c, "static int32_t dn_bake_ce_sun_rig_mod2(", "static int32_t dn_bake_ce_sun_rig_antr(")
    idx_moon = rig_fn.find('"moon_light"')
    idx_sun = rig_fn.find('"sun_light"')
    assert 0 <= idx_moon < idx_sun, "moon_light must precede sun_light for model_find_marker binary search"
    assert "dn_sort_live_model_markers(markers, old_m + 1);" in dn_c
    assert "dn_sort_ce_model_markers(out->data + new_mk_foff, old_m + 1);" in dn_c

    # 5. Live Day/Night ticks in both Monitor and [Tab] Spartan modes inside Forge
    assert "openforge_env_tick_live(dt, (g_forge_session_enabled && !openforge_test_mode_from_editor_active()) ? 1 : 0);" in hooks_c
    assert "dn->preview_time_hours = 10.5f;" in dn_c

    # 6. Live runtime schi clears lens_flare.index (0x44) to NONE
    assert "dn_w32(buf + 0x44u, 0xFFFFFFFFu);" in dn_c

    # 7. Vanilla OpenCE / Halo CE v609 Dual-Sky part & shader limits (max 32) and CYCLE Day Sky picker
    env_c = _read("port/openforge/src/openforge_env_studio.c")
    assert "#define DN_DUAL_MAX_PARTS   32" in dn_c
    assert "#define DN_DUAL_MAX_SHADERS 32" in dn_c
    assert 'DAY SKY TAG [ENTER]:' in env_c
    assert "ev_open_tag_picker_ex('sky ', -1, 2);" in env_c
    assert "case OPENFORGE_ENV_TAB_CYCLE: return 23;" in env_c

