#!/usr/bin/env python3
"""Generate high-resolution (1920x1080) Halo-style optical visor HUD overlays for Forge Monitor mode."""

from pathlib import Path
import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
UI_DIR = ROOT / "port/openforge/assets/ui"

WIDTH = 1920
HEIGHT = 1080

# Aspect-corrected circular radii (normalized to screen height; center = 0).
# Option B: Soft Visor Veil at 72% opacity with peripheral wash extending to all screen edges.
R_INNER = 0.600
R_OUTER = 0.650
ALPHA_SCALE = 0.72


def _clamp01(a: np.ndarray) -> np.ndarray:
    return np.clip(a, 0.0, 1.0)


def _smoothstep(edge0: float, edge1: float, x: np.ndarray) -> np.ndarray:
    t = _clamp01((x - edge0) / (edge1 - edge0))
    return t * t * (3.0 - 2.0 * t)


def render_visor_rgba(theme: str) -> np.ndarray:
    if theme == "yellow":
        core_rgb = np.array([255.0, 236.0, 138.0], dtype=np.float32)
        accent_rgb = np.array([250.0, 204.0, 42.0], dtype=np.float32)
        haze_rgb = np.array([235.0, 165.0, 24.0], dtype=np.float32)
    else:
        core_rgb = np.array([185.0, 240.0, 255.0], dtype=np.float32)
        accent_rgb = np.array([72.0, 198.0, 255.0], dtype=np.float32)
        haze_rgb = np.array([34.0, 148.0, 245.0], dtype=np.float32)

    aspect = float(WIDTH) / float(HEIGHT)
    xs = ((np.arange(WIDTH, dtype=np.float32) + 0.5) / float(WIDTH) - 0.5) * aspect
    ys = (np.arange(HEIGHT, dtype=np.float32) + 0.5) / float(HEIGHT) - 0.5
    dx = xs[None, :]
    dy = ys[:, None]

    r = np.hypot(dx, dy)
    adx = np.abs(dx)
    ady = np.abs(dy)
    ang_deg = np.degrees(np.arctan2(ady, np.maximum(adx, 1e-6)))

    # Smooth arc envelope tapering cleanly before reaching 12/6 o'clock
    arc_env = 1.0 - _smoothstep(54.0, 72.0, ang_deg)
    eq_focus = 0.65 + 0.35 * (1.0 - _smoothstep(0.0, 52.0, ang_deg))

    # 1. Dual primary optical lens rings (sharp sub-pixel AA line + smooth optical bloom)
    px_unit = 1.0 / float(HEIGHT)
    d_in = np.abs(r - R_INNER)
    d_out = np.abs(r - R_OUTER)
    d_arc = np.minimum(d_in, d_out)

    ring_core = (1.0 - _smoothstep(1.0 * px_unit, 2.6 * px_unit, d_arc)) * arc_env * eq_focus
    ring_bloom = (1.0 - _smoothstep(1.8 * px_unit, 10.5 * px_unit, d_arc)) * 0.40 * arc_env * eq_focus

    # 2. Translucent frosted glass channel strictly between R_INNER and R_OUTER
    in_channel = (r >= R_INNER) & (r <= R_OUTER)
    span_t = _clamp01((r - R_INNER) / (R_OUTER - R_INNER))
    edge_bevel = np.power(np.abs(span_t * 2.0 - 1.0), 1.6) * 0.55 + 0.45
    # Ultra-fine horizontal optical scanline texture (very subtle)
    scan_mod = 0.92 + 0.08 * np.sin(ys[:, None] * float(HEIGHT) * (np.pi * 0.5))
    channel_a = np.where(in_channel, 0.145 * edge_bevel * scan_mod * arc_env, 0.0)

    # 3. Delicate Halo 3 radial graduation ticks inside the lens channel
    tick_zone = (ang_deg <= 46.5) & (r >= R_INNER + 3.0 * px_unit) & (r <= R_OUTER - 3.0 * px_unit)
    # Minor ticks every 3.0 deg (1.2 px half-width along arc)
    arc_len_per_deg = r * (np.pi / 180.0)
    minor_phase = np.abs(((ang_deg + 1.5) % 3.0) - 1.5) * arc_len_per_deg
    minor_line = (1.0 - _smoothstep(0.6 * px_unit, 1.5 * px_unit, minor_phase))
    minor_radial = (r <= R_INNER + 0.011) | (r >= R_OUTER - 0.011)
    minor_ticks = np.where(tick_zone & minor_radial, minor_line * 0.28 * (1.0 - _smoothstep(34.0, 46.5, ang_deg)), 0.0)

    # Major ticks every 15 deg (longer radial hairline)
    major_phase = np.abs(((ang_deg + 7.5) % 15.0) - 7.5) * arc_len_per_deg
    major_line = 1.0 - _smoothstep(0.8 * px_unit, 1.8 * px_unit, major_phase)
    major_radial = (r >= R_INNER + 0.005) & (r <= R_OUTER - 0.005)
    major_ticks = np.where(tick_zone & major_radial, major_line * 0.48, 0.0)

    # 4. Sleek inner optical filament arc (R = 0.438, +/-25 deg around equator)
    r_sub = R_INNER - 0.012
    sub_env = 1.0 - _smoothstep(18.0, 26.0, ang_deg)
    sub_arc = (1.0 - _smoothstep(0.9 * px_unit, 2.2 * px_unit, np.abs(r - r_sub))) * 0.55 * sub_env

    # 5. Stepped outer Forerunner housing brackets (subtle dual-segment tabs just outside R_OUTER)
    r_brk = R_OUTER + 0.009
    brk_seg1 = _smoothstep(11.0, 12.5, ang_deg) * (1.0 - _smoothstep(23.5, 25.0, ang_deg))
    brk_seg2 = _smoothstep(33.0, 34.5, ang_deg) * (1.0 - _smoothstep(43.5, 45.0, ang_deg))
    brk_env = np.maximum(brk_seg1, brk_seg2)
    outer_bracket = (1.0 - _smoothstep(1.0 * px_unit, 2.3 * px_unit, np.abs(r - r_brk))) * 0.52 * brk_env

    # 6. Cardinal horizontal equator chevron/pip pointing inward from R_INNER at 3/9 o'clock
    pip_d = np.maximum(np.abs(ady * 1.15 - (R_INNER - 0.012 - r) * 0.55), np.abs(r - (R_INNER - 0.016)) - 0.012)
    pip_mask = (r >= R_INNER - 0.028) & (r <= R_INNER - 0.004) & (ady <= 0.012) & (ady <= (R_INNER - 0.003 - r) * 0.72)
    equator_pip = np.where(pip_mask, (1.0 - _smoothstep(0.5 * px_unit, 1.8 * px_unit, pip_d)) * 0.65, 0.0)

    # 7. Option B: Soft outer optical visor veil extending all the way to the screen edges/corners
    r_corner = float(np.hypot(aspect * 0.5, 0.5))
    wash_t = _clamp01((r - R_OUTER) / (r_corner - R_OUTER))
    wash_fade = 0.42 + 0.58 * np.power(1.0 - _smoothstep(0.0, 1.0, wash_t), 1.45)
    outer_wash_a = np.where(r > R_OUTER, 0.22 * wash_fade * arc_env, 0.0)

    # Composite layers cleanly (no additive blowouts, smooth highlights)
    core_strength = _clamp01(ring_core * 0.85 + major_ticks * 0.65 + equator_pip * 0.75 + sub_arc * 0.55 + outer_bracket * 0.55)
    accent_strength = _clamp01(ring_bloom * 0.65 + minor_ticks * 0.80 + outer_bracket * 0.40)

    total_a = _clamp01(
        (
            channel_a
            + outer_wash_a
            + ring_core * 0.62
            + ring_bloom * 0.26
            + minor_ticks
            + major_ticks * 0.55
            + sub_arc * 0.52
            + outer_bracket * 0.48
            + equator_pip * 0.58
        )
        * ALPHA_SCALE
    )

    # Hard-zero strictly interior center only so outer visor veil reaches every edge
    clear_mask = r < (R_INNER - 0.032)
    total_a = np.where(clear_mask, 0.0, total_a)

    # Color mix: haze -> accent -> crisp core highlight
    highlight_mix = _clamp01(core_strength * 0.75 + accent_strength * 0.30)
    rgb = (
        haze_rgb[None, None, :] * (1.0 - highlight_mix[:, :, None])
        + accent_rgb[None, None, :] * (accent_strength[:, :, None] * 0.55)
        + core_rgb[None, None, :] * (core_strength[:, :, None] * 0.85)
    )
    # Re-normalize soft glow blend cleanly between haze_rgb and core_rgb
    rgb = haze_rgb[None, None, :] + (accent_rgb - haze_rgb)[None, None, :] * _clamp01(accent_strength + core_strength)[:, :, None] \
        + (core_rgb - accent_rgb)[None, None, :] * _clamp01(core_strength * 0.90)[:, :, None]

    rgba = np.zeros((HEIGHT, WIDTH, 4), dtype=np.uint8)
    rgba[:, :, :3] = np.clip(np.rint(rgb), 0.0, 255.0).astype(np.uint8)
    rgba[:, :, 3] = np.clip(np.rint(total_a * 255.0), 0.0, 255.0).astype(np.uint8)
    # Zero RGB on completely transparent pixels for crisp bilinear sampling
    rgba[rgba[:, :, 3] == 0, :3] = 0
    return rgba


def main() -> None:
    UI_DIR.mkdir(parents=True, exist_ok=True)
    for theme, fname in (("blue", "monitor_hud_blue.png"), ("yellow", "monitor_hud_yellow.png")):
        rgba = render_visor_rgba(theme)
        out_path = UI_DIR / fname
        Image.fromarray(rgba, mode="RGBA").save(out_path, optimize=True)
        # Verify clear center, extended soft veil at edges, and lightly translucent HUD corners
        a = rgba[:, :, 3]
        assert a[HEIGHT // 2, WIDTH // 2] == 0, f"{fname}: center not clear"
        assert 0 < a[HEIGHT // 2, 0] < 45, f"{fname}: left edge missing soft veil ({a[HEIGHT // 2, 0]})"
        assert 0 < a[HEIGHT // 2, WIDTH - 1] < 45, f"{fname}: right edge missing soft veil"
        assert a[HEIGHT // 2, 0] < a[HEIGHT // 2, int(WIDTH * 0.13)], f"{fname}: outer fade does not decay"
        assert 0 < a[int(HEIGHT * 0.80), int(WIDTH * 0.11)] < 45, f"{fname}: radar veil out of range"
        assert 0 < a[int(HEIGHT * 0.11), int(WIDTH * 0.86)] < 45, f"{fname}: shield bar veil out of range"
        assert 0 < a[int(HEIGHT * 0.20), int(WIDTH * 0.86)] < 45, f"{fname}: forge counter veil out of range"
        assert 0 < a[int(HEIGHT * 0.11), int(WIDTH * 0.12)] < 45, f"{fname}: ammo veil out of range"
        print(f"Generated {out_path} ({WIDTH}x{HEIGHT} RGBA, peak_alpha={int(a.max())}, edge_alpha={int(a[HEIGHT // 2, 0])})")


if __name__ == "__main__":
    main()
