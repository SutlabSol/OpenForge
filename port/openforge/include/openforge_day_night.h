/*
 * OPENFORGE_DAY_NIGHT.H
 *
 * 1-Click Dynamic Day/Night Cycle & Moving Sun for OpenForge.
 * Generates self-contained procedural vanilla Halo CE v609 / OpenCE sky,
 * model, animation, bitmap, shader, overhead light rig, and optional
 * HaloScript tags with zero external donor assets required.
 */

#ifndef OPENFORGE_DAY_NIGHT_H
#define OPENFORGE_DAY_NIGHT_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OF_DN_LUT_W 256
#define OF_DN_LUT_H 64
#define OF_DN_MASK_W 256
#define OF_DN_MASK_H 8
#define OF_DN_CLOUD_SZ 128
#define OF_DN_STAR_SZ 128
#define OF_DN_DISC_SZ 64
#define OF_DN_ANIM_FRAMES 64
#define OF_DN_ANIM_FRAME_SIZE 16 /* 2 rotating nodes (sun_orbit, star_dome) * 8 bytes */
#define OF_DN_DUAL_ANIM_FRAME_SIZE_LOCKED 8
#define OF_DN_DUAL_ANIM_FRAME_SIZE_SPIN 16
#define OF_DN_SKY_RADIUS 90000.0f

#define OF_DN_MIN_PERIOD_SEC 60.0f
#define OF_DN_MAX_PERIOD_SEC 1800.0f /* 30 minutes */

enum openforge_dn_mode
{
	OF_DN_MODE_FULL_CYCLE = 0,       /* Procedural Dawn/Day/Dusk/Night Sky + Sun/Moon + Stars + Light */
	OF_DN_MODE_MOVING_SUN_KEEP_SKY,  /* Keeps active map skybox, adds orbiting sun/flare + light */
	OF_DN_MODE_DUAL_SKY_BLEND,       /* Day Sky <-> Imported Night/Space Sky cross-fade + rotation */
	OF_DN_MODE_COUNT
};

enum openforge_dn_palette
{
	OF_DN_PALETTE_HALO_RING = 0,     /* Classic Halo cobalt day / golden dusk / deep indigo night */
	OF_DN_PALETTE_TROPICAL_SUNSET,   /* Turquoise day / fiery magenta-orange sunset */
	OF_DN_PALETTE_ARCTIC_TWILIGHT,   /* Pale-blue day / violet twilight / aurora tint */
	OF_DN_PALETTE_DESERT_SCORCH,     /* Arid gold day / crimson dusk / clear desert stars */
	OF_DN_PALETTE_BLOOD_MOON,        /* Stormy slate day / glowing crimson moonlit night */
	OF_DN_PALETTE_COUNT
};

enum openforge_dn_mood_tint
{
	OF_DN_MOOD_OFF = 0,
	OF_DN_MOOD_SUBTLE,               /* Gentle HUD-safe screen filter tint */
	OF_DN_MOOD_CINEMATIC             /* Richer tint for atmospheric SP/Firefight */
};

enum openforge_dn_sky_extras
{
	OF_DN_EXTRAS_ALL = 0,            /* Stars + Moon + Drifting Clouds */
	OF_DN_EXTRAS_NO_CLOUDS,          /* Stars + Moon, clear sky */
	OF_DN_EXTRAS_SUN_SKY_ONLY        /* Pure Sky Dome + Sun */
};

enum openforge_dn_lighting_style
{
	OF_DN_LIGHT_DARK_SUN_MOON = 0,   /* Dark night base lightmap + wide orbiting Sun & Moon lights */
	OF_DN_LIGHT_TWILIGHT_BALANCED,   /* Neutral twilight lightmap + softer Sun/Moon wash */
	OF_DN_LIGHT_SKY_ONLY,            /* Sky + Sun/Moon/Stars/Clouds only (no orbiting light rig) */
	OF_DN_LIGHT_STYLE_COUNT
};

struct openforge_day_night_state
{
	int enabled;                     /* Master 1-click toggle */
	int mode;                        /* enum openforge_dn_mode */
	int palette;                     /* enum openforge_dn_palette */
	float cycle_period_sec;          /* Full 24h cycle in seconds (60..1800, default 300) */
	float start_time_hours;          /* 0.0..24.0 starting match hour (default 6.5 = Dawn) */
	float orbit_azimuth_deg;         /* Compass path East->West (0..360, default 90) */
	float orbit_tilt_deg;            /* Solar arc inclination from zenith (5..65, default 22) */
	int dynamic_sun_light;           /* Orbiting dynamic 'ligh' + 'mach' rig (default 1) */
	float dynamic_light_intensity;   /* 0.2..2.0 (default 1.0) */
	int lighting_style;              /* enum openforge_dn_lighting_style (default DARK_SUN_MOON) */
	int auto_twilight_lightmap;      /* Auto-trigger base lightmap bake (default 1) */
	int screen_mood_tint;            /* enum openforge_dn_mood_tint (default SUBTLE) */
	int sky_extras;                  /* enum openforge_dn_sky_extras (default ALL) */
	int auto_night_lamps;            /* Toggle dusk-to-dawn lamps via HS (default 1) */
	/* Dual-Sky Cross-Fade donor & live alignment rotation */
	char night_sky_tag_path[128];
	char night_sky_source_map[260];
	float day_sky_yaw_deg;
	float day_sky_pitch_deg;
	float day_sky_roll_deg;
	float night_sky_yaw_deg;
	float night_sky_pitch_deg;
	float night_sky_roll_deg;
	int night_sky_spin;
	/* Editor-only live preview state (never alters baked gameplay) */
	float preview_time_hours;        /* Live scrubbed hour (0..24) */
	int preview_speed_idx;           /* 0=PAUSED, 1=1x, 2=10x, 3=30x, 4=60x (default 2 = 10x) */
};

struct forge_byte_buf;

/* Defaults & labels */
void openforge_dn_fill_defaults(struct openforge_day_night_state *dn);
char const *openforge_dn_palette_name(int pal);
char const *openforge_dn_mode_name(int mode);
char const *openforge_dn_mood_name(int mood);
char const *openforge_dn_extras_name(int extras);
char const *openforge_dn_lighting_style_name(int style);
char const *openforge_dn_phase_name(float hour);
char const *openforge_dn_speed_label(int speed_idx);
float openforge_dn_cycle_preset_next(float cur_sec, int dir);

/* Pure deterministic math & procedural pixel/animation builders (harness-testable) */
void openforge_dn_sun_direction(struct openforge_day_night_state const *dn, float hour, float out_dir[3]);
void openforge_dn_sample_sky_lut(int palette, float hour, float elev_v, uint8_t out_rgba[4]);
void openforge_dn_sample_sun_color(int palette, float hour, float out_rgb[3]);
void openforge_dn_sample_fog(
	int palette,
	float hour,
	float out_rgb[3],
	float *out_density,
	float *out_start,
	float *out_opaque);
void openforge_dn_build_sky_lut_pixels(int palette, uint32_t *out_argb);
void openforge_dn_build_tod_mask_pixels(int palette, uint32_t *out_argb);
void openforge_dn_build_cloud_pixels(uint32_t *out_argb);
void openforge_dn_build_star_pixels(uint32_t *out_argb);
void openforge_dn_build_sun_pixels(uint32_t *out_argb);
void openforge_dn_build_moon_pixels(int palette, uint32_t *out_argb);
void openforge_dn_euler_to_halo_quat(
	float yaw_deg,
	float pitch_deg,
	float roll_deg,
	float out_q[4]);
void openforge_dn_build_orbit_antr_frames(
	struct openforge_day_night_state const *dn,
	int frame_count,
	uint8_t *out_frame_bytes);
void openforge_dn_build_dual_antr_frames(
	struct openforge_day_night_state const *dn,
	int frame_count,
	uint8_t *out_frame_bytes);

/* Live Monitor preview lifecycle */
void openforge_dn_apply_live(struct openforge_day_night_state const *dn, long orig_sky_idx);
void openforge_dn_tick_live(struct openforge_day_night_state *dn, float dt_sec, int in_monitor_mode);
void openforge_dn_render_3d_gizmo(struct openforge_day_night_state const *dn, int show_gizmo);
void openforge_dn_restore_live(long orig_sky_idx);
void openforge_dn_level_reset(void);

/* .ofproj persistence */
void openforge_dn_write_ofproj(FILE *f, struct openforge_day_night_state const *dn);
int openforge_dn_parse_ofproj_line(char const *line, struct openforge_day_night_state *dn);

/* Vanilla HaloScript generator (strictly allowlisted functions) */
int openforge_dn_needs_hs(struct openforge_day_night_state const *dn);
size_t openforge_dn_generate_hs(struct openforge_day_night_state const *dn, char *out_buf, size_t out_cap);

/* Vanilla CE v609 map baking */
int openforge_dn_bake_into_ce(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t *io_scnr_off,
	struct openforge_day_night_state const *dn);

#ifdef __cplusplus
}
#endif

#endif /* OPENFORGE_DAY_NIGHT_H */
