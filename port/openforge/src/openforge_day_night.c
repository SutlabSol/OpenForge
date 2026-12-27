/*
 * OPENFORGE_DAY_NIGHT.C
 *
 * 1-Click Dynamic Day/Night Cycle & Moving Sun implementation.
 * Synthesizes pure vanilla Halo CE v609 / OpenCE compatible tags:
 *   - Procedural 256x64 Sky-Cycle LUT, 256x4 ToD mask, 128x128 clouds/stars, 64x64 sun/moon
 *   - 3-node geodesic sky 'mod2' + 64-frame uncompressed 8-byte quaternion 'antr'
 *   - Time-animated 'soso' sky dome + 'schi' star/cloud/sun/moon shaders
 *   - Overhead orbiting dynamic 'mach' + 'ligh' rig synced via device_group
 *   - Optional HUD-safe vanilla HaloScript mood tint & dusk-to-dawn lamps
 *
 * Compiles strictly as C89 (gnu89) with -Wall -Wextra (0 warnings).
 */

#include "cseries.h"
#include "math/real_math.h"
#include "tag_files/tag_groups.h"
#include "bitmaps/bitmap_group.h"
#include "devices/device_definitions.h"
#include "models/model_definitions.h"
#include "models/models.h"
#include "models/model_animation_definitions.h"
#include "objects/objects.h"
#include "objects/object_lights.h"
#include "rasterizer/rasterizer_geometry.h"
#include "model_geometry_types.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "scenario/sky_definitions.h"
#include "structures/structure_bsp_definitions.h"
#include "openforge_engine.h"
#include "openforge_day_night.h"
#include "openforge_cache_builder.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef char dn_verify_animation_size[
	sizeof(struct animation) == 0xB4 ? 1 : -1];
typedef char dn_verify_animation_rot_flags_offset[
	offsetof(struct animation, nodes_with_rotation_flags) == 0x6C ? 1 : -1];
typedef char dn_verify_animation_data_offset[
	offsetof(struct animation, data) == 0xA0 ? 1 : -1];
typedef char dn_verify_machine_def_size[
	sizeof(struct machine_definition) == 0x324 ? 1 : -1];
typedef char dn_verify_machine_def_dev_flags_offset[
	offsetof(struct machine_definition, device.flags) == 0x17C ? 1 : -1];
typedef char dn_verify_machine_def_type_offset[
	offsetof(struct machine_definition, machine.type) == 0x290 ? 1 : -1];
typedef char dn_verify_obj_attach_size[
	sizeof(struct object_attachment_definition) == 0x48 ? 1 : -1];
typedef char dn_verify_obj_attach_pscale_offset[
	offsetof(struct object_attachment_definition, primary_scale_function_reference) == 0x30 ? 1 : -1];
typedef char dn_verify_obj_func_size[
	sizeof(struct object_function_definition) == 0x168 ? 1 : -1];
typedef char dn_verify_model_node_size[
	sizeof(struct model_node) == 0x9C ? 1 : -1];
typedef char dn_verify_model_node_inv_offset[
	offsetof(struct model_node, runtime_default_inverse_matrix) == 0x68 ? 1 : -1];

#undef malloc
#undef calloc
#undef realloc
#undef free

#define DN_PI 3.14159265358979323846f
#define DN_DEG_TO_RAD 0.017453292519943295f
#define DN_QUAT_SCALE 32767.0f
/* Halo's _periodic_function_slide table advances at 25.6 * 0.027343748 = 0.7x cycles per period. */
#define DN_SLIDE_PERIOD_SCALE 0.7f

#define DN_SKY_TAG_PATH      "openforge\\day_night\\sky_cycle"
#define DN_SKY_MOD_PATH      "openforge\\day_night\\sky_cycle_mod2"
#define DN_SKY_ANTR_PATH     "openforge\\day_night\\sky_orbit"
#define DN_KEEP_SKY_TAG_PATH "openforge\\day_night\\sky_keep_orbit"
#define DN_KEEP_SKY_MOD_PATH "openforge\\day_night\\sky_keep_mod2"
#define DN_KEEP_SKY_ANTR_PATH "openforge\\day_night\\sky_keep_antr"
#define DN_DUAL_SKY_TAG_PATH  "openforge\\day_night\\sky_dual"
#define DN_DUAL_SKY_MOD_PATH  "openforge\\day_night\\sky_dual_mod2"
#define DN_DUAL_SKY_ANTR_PATH "openforge\\day_night\\sky_dual_antr"
#define DN_LUT_BITM_PATH     "openforge\\day_night\\sky_lut"
#define DN_MASK_BITM_PATH    "openforge\\day_night\\tod_mask"
#define DN_CLOUD_BITM_PATH   "openforge\\day_night\\clouds"
#define DN_STAR_BITM_PATH    "openforge\\day_night\\stars"
#define DN_SUN_BITM_PATH     "openforge\\day_night\\sun_disc"
#define DN_MOON_BITM_PATH    "openforge\\day_night\\moon_disc"
#define DN_SHDR_SKY_PATH     "openforge\\day_night\\sky_gradient"
#define DN_SHDR_STARS_PATH   "openforge\\day_night\\sky_stars"
#define DN_SHDR_CLOUDS_PATH  "openforge\\day_night\\sky_clouds"
#define DN_SHDR_SUN_PATH     "openforge\\day_night\\sun_disc_shdr"
#define DN_SHDR_MOON_PATH    "openforge\\day_night\\moon_disc_shdr"
#define DN_RIG_LIGHT_PATH    "openforge\\day_night\\sun_light"
#define DN_RIG_BOOST_LIGHT_PATH "openforge\\day_night\\sun_light_boost"
#define DN_RIG_MOON_LIGHT_PATH "openforge\\day_night\\moon_light"
#define DN_RIG_MOD_PATH      "openforge\\day_night\\sun_rig_mod2"
#define DN_RIG_ANTR_PATH     "openforge\\day_night\\sun_rig_antr"
#define DN_RIG_MACH_PATH     "openforge\\day_night\\sun_rig_mach"

struct forge_byte_buf
{
	uint8_t *data;
	uint32_t size;
	uint32_t capacity;
};

/* External engine & OpenForge hooks */
extern uint32_t openforge_cb_active_tag_base(void);
extern void openforge_cb_ensure_tag_names_relocated(struct forge_byte_buf *out, uint32_t tag_data_offset);
extern void openforge_cb_init_schema_null_refs(struct forge_byte_buf *out, uint32_t tag_data_offset, uint32_t group_tag, uint32_t elem_foff);
extern int16_t openforge_cb_ensure_palette_ex(struct forge_byte_buf *out, uint32_t tag_data_offset, uint32_t scnr_foff, uint32_t pal_off, uint32_t elem_size, int32_t tag_idx);
extern int32_t openforge_cb_alloc_custom_tag(struct forge_byte_buf *out, uint32_t tag_data_offset, uint32_t scnr_off, uint32_t g0, uint32_t g1, uint32_t g2, char const *tag_name, uint32_t def_foff, uint32_t *out_handle, uint32_t *out_name_addr);
extern uint32_t openforge_cb_buf_alloc(struct forge_byte_buf *buf, uint32_t size, uint32_t align);
extern int32_t openforge_cb_out_find_tag(struct forge_byte_buf const *out, uint32_t tag_data_offset, uint32_t group_tag, char const *tag_path);
extern uint32_t openforge_cb_append_element(struct forge_byte_buf *out, uint32_t tag_data_offset, uint32_t scnr_foff, uint32_t blk_off, uint32_t elem_sz);
extern int openforge_cb_splice_pre_tag_media(struct forge_byte_buf *out, uint32_t *io_tag_data_offset, void const *bytes, uint32_t sz, uint32_t *out_foff);
extern int openforge_cb_splice_model_raw(struct forge_byte_buf *out, uint32_t *io_tag_data_offset, void const *verts, uint32_t verts_sz, void const *indices, uint32_t indices_sz, uint32_t *out_vtx_rel, uint32_t *out_idx_rel);

extern void openforge_render_sky_set_preview_phase(short slot, real phase, boolean override_enabled);
extern void openforge_shader_set_preview_time_override(boolean enabled, real time_sec);

extern void *openforge_rt_session_calloc(size_t size);
extern void *openforge_rt_phys_alloc(size_t size);
extern long openforge_rt_create_a8r8g8b8_bitmap_tag(char const *tag_path, int width, int height, uint32_t const *argb_pixels, struct bitmap_data **out_bmp);
extern void openforge_rt_update_bitmap_pixels(struct bitmap_data *bmp, uint32_t const *argb_pixels, int width, int height);

extern void *cache_files_tag_instances(long *count);
extern long forge_resolve_engine_tag(uint32_t group_tag, char const *tag_path, uint32_t *out_actual_group);
extern void openforge_draw_world_line(float const from[3], float const to[3], int color_id, float thickness);
extern void openforge_draw_world_diamond(float const center[3], float radius, int color_id);

/* ---------- cycle length & speed presets */

static float const s_dn_cycle_presets[] = {
	60.0f, 180.0f, 300.0f, 600.0f, 900.0f, 1200.0f, 1800.0f
};
static int const s_dn_cycle_preset_count = (int)(sizeof(s_dn_cycle_presets) / sizeof(s_dn_cycle_presets[0]));

static char const *const s_dn_speed_labels[5] = {
	"PAUSED", "1X", "10X", "30X", "60X"
};
static float const s_dn_speed_mults[5] = {
	0.0f, 1.0f, 10.0f, 30.0f, 60.0f
};

/* ---------- atmosphere palettes */

struct dn_stop
{
	float h;
	float zen[3];
	float mid[3];
	float hor[3];
	float sun[3];
	float cloud[3];
};

struct dn_palette_def
{
	char const *name;
	int stop_count;
	struct dn_stop const *stops;
	float moon_rgb[3];
};

static struct dn_stop const s_pal_halo[] = {
	{ 0.00f, { 0.02f, 0.04f, 0.11f }, { 0.04f, 0.08f, 0.22f }, { 0.09f, 0.14f, 0.31f }, { 0.67f, 0.78f, 1.00f }, { 0.15f, 0.20f, 0.36f } },
	{ 5.00f, { 0.04f, 0.06f, 0.16f }, { 0.11f, 0.13f, 0.31f }, { 0.31f, 0.23f, 0.36f }, { 1.00f, 0.66f, 0.47f }, { 0.38f, 0.31f, 0.46f } },
	{ 6.50f, { 0.09f, 0.20f, 0.46f }, { 0.42f, 0.40f, 0.62f }, { 0.99f, 0.66f, 0.41f }, { 1.00f, 0.84f, 0.56f }, { 1.00f, 0.78f, 0.59f } },
	{ 9.00f, { 0.09f, 0.31f, 0.66f }, { 0.26f, 0.56f, 0.88f }, { 0.70f, 0.84f, 0.96f }, { 1.00f, 0.96f, 0.86f }, { 0.94f, 0.96f, 1.00f } },
	{ 12.0f, { 0.07f, 0.26f, 0.62f }, { 0.20f, 0.51f, 0.85f }, { 0.65f, 0.82f, 0.96f }, { 1.00f, 0.99f, 0.93f }, { 0.97f, 0.99f, 1.00f } },
	{ 15.5f, { 0.09f, 0.28f, 0.61f }, { 0.31f, 0.53f, 0.81f }, { 0.80f, 0.82f, 0.85f }, { 1.00f, 0.93f, 0.75f }, { 0.97f, 0.93f, 0.88f } },
	{ 17.75f,{ 0.13f, 0.10f, 0.31f }, { 0.58f, 0.28f, 0.36f }, { 0.99f, 0.50f, 0.19f }, { 1.00f, 0.75f, 0.38f }, { 1.00f, 0.64f, 0.38f } },
	{ 18.8f, { 0.06f, 0.06f, 0.20f }, { 0.28f, 0.15f, 0.34f }, { 0.78f, 0.32f, 0.21f }, { 1.00f, 0.49f, 0.23f }, { 0.56f, 0.31f, 0.36f } },
	{ 20.5f, { 0.03f, 0.04f, 0.13f }, { 0.06f, 0.09f, 0.24f }, { 0.15f, 0.16f, 0.34f }, { 0.67f, 0.78f, 1.00f }, { 0.18f, 0.22f, 0.37f } },
	{ 24.0f, { 0.02f, 0.04f, 0.11f }, { 0.04f, 0.08f, 0.22f }, { 0.09f, 0.14f, 0.31f }, { 0.67f, 0.78f, 1.00f }, { 0.15f, 0.20f, 0.36f } }
};

static struct dn_stop const s_pal_tropical[] = {
	{ 0.00f, { 0.02f, 0.05f, 0.13f }, { 0.04f, 0.13f, 0.26f }, { 0.08f, 0.21f, 0.35f }, { 0.69f, 0.91f, 1.00f }, { 0.15f, 0.27f, 0.38f } },
	{ 6.50f, { 0.11f, 0.26f, 0.50f }, { 0.64f, 0.36f, 0.56f }, { 1.00f, 0.65f, 0.48f }, { 1.00f, 0.84f, 0.62f }, { 1.00f, 0.78f, 0.69f } },
	{ 12.0f, { 0.04f, 0.38f, 0.66f }, { 0.14f, 0.67f, 0.83f }, { 0.66f, 0.93f, 0.93f }, { 1.00f, 0.99f, 0.90f }, { 0.97f, 0.99f, 1.00f } },
	{ 17.75f,{ 0.18f, 0.07f, 0.34f }, { 0.75f, 0.21f, 0.49f }, { 1.00f, 0.54f, 0.22f }, { 1.00f, 0.74f, 0.38f }, { 1.00f, 0.54f, 0.58f } },
	{ 20.5f, { 0.03f, 0.07f, 0.17f }, { 0.09f, 0.13f, 0.29f }, { 0.19f, 0.18f, 0.37f }, { 0.69f, 0.91f, 1.00f }, { 0.18f, 0.25f, 0.38f } },
	{ 24.0f, { 0.02f, 0.05f, 0.13f }, { 0.04f, 0.13f, 0.26f }, { 0.08f, 0.21f, 0.35f }, { 0.69f, 0.91f, 1.00f }, { 0.15f, 0.27f, 0.38f } }
};

static struct dn_stop const s_pal_arctic[] = {
	{ 0.00f, { 0.02f, 0.05f, 0.13f }, { 0.03f, 0.13f, 0.24f }, { 0.09f, 0.25f, 0.35f }, { 0.75f, 0.93f, 1.00f }, { 0.19f, 0.34f, 0.44f } },
	{ 6.50f, { 0.13f, 0.23f, 0.45f }, { 0.42f, 0.50f, 0.75f }, { 0.85f, 0.77f, 0.88f }, { 0.95f, 0.92f, 1.00f }, { 0.89f, 0.88f, 0.96f } },
	{ 12.0f, { 0.19f, 0.40f, 0.68f }, { 0.48f, 0.67f, 0.89f }, { 0.85f, 0.93f, 0.98f }, { 0.96f, 0.99f, 1.00f }, { 0.96f, 0.99f, 1.00f } },
	{ 17.75f,{ 0.13f, 0.13f, 0.36f }, { 0.44f, 0.33f, 0.62f }, { 0.80f, 0.58f, 0.75f }, { 0.96f, 0.81f, 0.91f }, { 0.83f, 0.69f, 0.86f } },
	{ 20.5f, { 0.02f, 0.06f, 0.15f }, { 0.05f, 0.16f, 0.28f }, { 0.12f, 0.29f, 0.38f }, { 0.75f, 0.93f, 1.00f }, { 0.20f, 0.36f, 0.46f } },
	{ 24.0f, { 0.02f, 0.05f, 0.13f }, { 0.03f, 0.13f, 0.24f }, { 0.09f, 0.25f, 0.35f }, { 0.75f, 0.93f, 1.00f }, { 0.19f, 0.34f, 0.44f } }
};

static struct dn_stop const s_pal_desert[] = {
	{ 0.00f, { 0.03f, 0.03f, 0.09f }, { 0.08f, 0.06f, 0.16f }, { 0.19f, 0.11f, 0.17f }, { 0.86f, 0.82f, 0.78f }, { 0.22f, 0.18f, 0.24f } },
	{ 6.50f, { 0.31f, 0.22f, 0.34f }, { 0.73f, 0.42f, 0.26f }, { 1.00f, 0.76f, 0.38f }, { 1.00f, 0.89f, 0.53f }, { 1.00f, 0.84f, 0.56f } },
	{ 12.0f, { 0.19f, 0.41f, 0.64f }, { 0.52f, 0.65f, 0.75f }, { 0.95f, 0.87f, 0.70f }, { 1.00f, 0.97f, 0.83f }, { 0.99f, 0.96f, 0.87f } },
	{ 17.75f,{ 0.22f, 0.07f, 0.13f }, { 0.64f, 0.19f, 0.14f }, { 0.97f, 0.48f, 0.13f }, { 1.00f, 0.66f, 0.25f }, { 0.96f, 0.52f, 0.28f } },
	{ 20.5f, { 0.05f, 0.04f, 0.10f }, { 0.11f, 0.07f, 0.16f }, { 0.23f, 0.13f, 0.18f }, { 0.86f, 0.82f, 0.78f }, { 0.24f, 0.19f, 0.25f } },
	{ 24.0f, { 0.03f, 0.03f, 0.09f }, { 0.08f, 0.06f, 0.16f }, { 0.19f, 0.11f, 0.17f }, { 0.86f, 0.82f, 0.78f }, { 0.22f, 0.18f, 0.24f } }
};

static struct dn_stop const s_pal_blood[] = {
	{ 0.00f, { 0.07f, 0.02f, 0.05f }, { 0.21f, 0.05f, 0.09f }, { 0.45f, 0.10f, 0.11f }, { 1.00f, 0.38f, 0.31f }, { 0.38f, 0.13f, 0.16f } },
	{ 6.50f, { 0.13f, 0.09f, 0.18f }, { 0.45f, 0.19f, 0.24f }, { 0.85f, 0.36f, 0.24f }, { 1.00f, 0.64f, 0.38f }, { 0.75f, 0.42f, 0.36f } },
	{ 12.0f, { 0.19f, 0.27f, 0.38f }, { 0.41f, 0.48f, 0.57f }, { 0.69f, 0.70f, 0.72f }, { 0.95f, 0.91f, 0.87f }, { 0.74f, 0.75f, 0.78f } },
	{ 17.75f,{ 0.15f, 0.05f, 0.10f }, { 0.53f, 0.11f, 0.16f }, { 0.91f, 0.27f, 0.13f }, { 1.00f, 0.45f, 0.24f }, { 0.78f, 0.28f, 0.23f } },
	{ 20.5f, { 0.09f, 0.03f, 0.06f }, { 0.25f, 0.06f, 0.10f }, { 0.50f, 0.12f, 0.13f }, { 1.00f, 0.38f, 0.31f }, { 0.42f, 0.14f, 0.17f } },
	{ 24.0f, { 0.07f, 0.02f, 0.05f }, { 0.21f, 0.05f, 0.09f }, { 0.45f, 0.10f, 0.11f }, { 1.00f, 0.38f, 0.31f }, { 0.38f, 0.13f, 0.16f } }
};

static struct dn_palette_def const s_palettes[OF_DN_PALETTE_COUNT] = {
	{ "HALO RING",       (int)(sizeof(s_pal_halo) / sizeof(s_pal_halo[0])),         s_pal_halo,     { 0.84f, 0.91f, 1.00f } },
	{ "TROPICAL SUNSET", (int)(sizeof(s_pal_tropical) / sizeof(s_pal_tropical[0])), s_pal_tropical, { 0.84f, 0.96f, 0.98f } },
	{ "ARCTIC TWILIGHT", (int)(sizeof(s_pal_arctic) / sizeof(s_pal_arctic[0])),     s_pal_arctic,   { 0.82f, 0.94f, 1.00f } },
	{ "DESERT SCORCH",   (int)(sizeof(s_pal_desert) / sizeof(s_pal_desert[0])),     s_pal_desert,   { 0.95f, 0.90f, 0.80f } },
	{ "BLOOD MOON",      (int)(sizeof(s_pal_blood) / sizeof(s_pal_blood[0])),       s_pal_blood,    { 1.00f, 0.36f, 0.29f } }
};

/* ---------- little-endian writers */

static void dn_w16(void *p, uint16_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void dn_w32(void *p, uint32_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = (uint8_t)(v & 0xFFu);
	b[1] = (uint8_t)((v >> 8) & 0xFFu);
	b[2] = (uint8_t)((v >> 16) & 0xFFu);
	b[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void dn_wf32(void *p, float v)
{
	uint32_t u;
	memcpy(&u, &v, sizeof(u));
	dn_w32(p, u);
}

static uint32_t dn_r32(void const *p)
{
	uint8_t const *b = (uint8_t const *)p;
	return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static float dn_clampf(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static uint8_t dn_to_u8(float v)
{
	int iv = (int)(dn_clampf(v, 0.0f, 1.0f) * 255.0f + 0.5f);
	if (iv < 0) iv = 0;
	if (iv > 255) iv = 255;
	return (uint8_t)iv;
}

static uint32_t dn_pack_argb(float a, float r, float g, float b)
{
	return ((uint32_t)dn_to_u8(a) << 24) |
		((uint32_t)dn_to_u8(r) << 16) |
		((uint32_t)dn_to_u8(g) << 8) |
		((uint32_t)dn_to_u8(b));
}

static float dn_lerp(float a, float b, float t)
{
	return a + (b - a) * t;
}

static float dn_wrap_hour(float h)
{
	float r = (float)fmod((double)h, 24.0);
	if (r < 0.0f) r += 24.0f;
	return r;
}

/* ---------- defaults & labels */

void openforge_dn_fill_defaults(struct openforge_day_night_state *dn)
{
	if (!dn)
		return;
	memset(dn, 0, sizeof(*dn));
	dn->enabled = 0;
	dn->mode = OF_DN_MODE_FULL_CYCLE;
	dn->palette = OF_DN_PALETTE_HALO_RING;
	dn->cycle_period_sec = 300.0f;
	dn->start_time_hours = 6.5f;
	dn->orbit_azimuth_deg = 90.0f;
	dn->orbit_tilt_deg = 22.0f;
	dn->dynamic_sun_light = 1;
	dn->dynamic_light_intensity = 1.0f;
	dn->lighting_style = OF_DN_LIGHT_DARK_SUN_MOON;
	dn->auto_twilight_lightmap = 1;
	dn->screen_mood_tint = OF_DN_MOOD_SUBTLE;
	dn->sky_extras = OF_DN_EXTRAS_ALL;
	dn->auto_night_lamps = 1;
	dn->preview_time_hours = 10.5f;
	dn->preview_speed_idx = 2; /* 10x live preview */
}

char const *openforge_dn_palette_name(int pal)
{
	if (pal < 0 || pal >= OF_DN_PALETTE_COUNT)
		pal = 0;
	return s_palettes[pal].name;
}

char const *openforge_dn_mode_name(int mode)
{
	if (mode == OF_DN_MODE_MOVING_SUN_KEEP_SKY) return "KEEP MAP SKY + SUN";
	if (mode == OF_DN_MODE_DUAL_SKY_BLEND) return "DUAL SKY CROSSFADE";
	return "FULL DYNAMIC SKY";
}

char const *openforge_dn_mood_name(int mood)
{
	if (mood == OF_DN_MOOD_OFF) return "OFF";
	if (mood == OF_DN_MOOD_CINEMATIC) return "CINEMATIC";
	return "SUBTLE";
}

char const *openforge_dn_extras_name(int extras)
{
	if (extras == OF_DN_EXTRAS_NO_CLOUDS) return "NO CLOUDS";
	if (extras == OF_DN_EXTRAS_SUN_SKY_ONLY) return "SUN + SKY ONLY";
	return "ALL ON";
}

char const *openforge_dn_lighting_style_name(int style)
{
	if (style == OF_DN_LIGHT_TWILIGHT_BALANCED) return "TWILIGHT BALANCED";
	if (style == OF_DN_LIGHT_SKY_ONLY) return "SKY ONLY (NO RIG)";
	return "MIDNIGHT BASE + SUN/MOON";
}

char const *openforge_dn_phase_name(float hour)
{
	float h = dn_wrap_hour(hour);
	if (h >= 5.2f && h < 7.5f) return "DAWN";
	if (h >= 7.5f && h < 11.0f) return "MORNING";
	if (h >= 11.0f && h < 15.0f) return "NOON";
	if (h >= 15.0f && h < 17.0f) return "AFTERNOON";
	if (h >= 17.0f && h < 18.6f) return "SUNSET";
	if (h >= 18.6f && h < 20.0f) return "TWILIGHT";
	return "MIDNIGHT";
}

char const *openforge_dn_speed_label(int speed_idx)
{
	if (speed_idx < 0) speed_idx = 0;
	if (speed_idx > 4) speed_idx = 4;
	return s_dn_speed_labels[speed_idx];
}

float openforge_dn_cycle_preset_next(float cur_sec, int dir)
{
	int best = 0, i;
	float best_d = 99999.0f;
	for (i = 0; i < s_dn_cycle_preset_count; i++)
	{
		float d = (float)fabs((double)(cur_sec - s_dn_cycle_presets[i]));
		if (d < best_d)
		{
			best_d = d;
			best = i;
		}
	}
	best += (dir < 0) ? -1 : 1;
	if (best < 0) best = s_dn_cycle_preset_count - 1;
	if (best >= s_dn_cycle_preset_count) best = 0;
	return s_dn_cycle_presets[best];
}

/* ---------- pure math: palette LUT & solar orbit */

static void dn_sample_stops(int palette, float hour, float out_zen[3], float out_mid[3], float out_hor[3], float out_sun[3], float out_cloud[3])
{
	struct dn_palette_def const *pd;
	float h;
	int i, c;

	if (palette < 0 || palette >= OF_DN_PALETTE_COUNT)
		palette = 0;
	pd = &s_palettes[palette];
	h = dn_wrap_hour(hour);

	for (i = 0; i < pd->stop_count - 1; i++)
	{
		struct dn_stop const *a = &pd->stops[i];
		struct dn_stop const *b = &pd->stops[i + 1];
		if (h >= a->h && h <= b->h)
		{
			float t = (b->h > a->h) ? ((h - a->h) / (b->h - a->h)) : 0.0f;
			float u = t * t * (3.0f - 2.0f * t);
			for (c = 0; c < 3; c++)
			{
				if (out_zen) out_zen[c] = dn_lerp(a->zen[c], b->zen[c], u);
				if (out_mid) out_mid[c] = dn_lerp(a->mid[c], b->mid[c], u);
				if (out_hor) out_hor[c] = dn_lerp(a->hor[c], b->hor[c], u);
				if (out_sun) out_sun[c] = dn_lerp(a->sun[c], b->sun[c], u);
				if (out_cloud) out_cloud[c] = dn_lerp(a->cloud[c], b->cloud[c], u);
			}
			return;
		}
	}
	for (c = 0; c < 3; c++)
	{
		if (out_zen) out_zen[c] = pd->stops[0].zen[c];
		if (out_mid) out_mid[c] = pd->stops[0].mid[c];
		if (out_hor) out_hor[c] = pd->stops[0].hor[c];
		if (out_sun) out_sun[c] = pd->stops[0].sun[c];
		if (out_cloud) out_cloud[c] = pd->stops[0].cloud[c];
	}
}

void openforge_dn_sample_sky_lut(int palette, float hour, float elev_v, uint8_t out_rgba[4])
{
	float zen[3], mid[3], hor[3], r, g, b;
	float v = dn_clampf(elev_v, 0.0f, 1.0f);
	dn_sample_stops(palette, hour, zen, mid, hor, NULL, NULL);

	/* Map upper sky hemisphere [0.0..0.50] to full zenith -> mid -> glowing horizon,
	   and lower hemisphere [0.50..1.00] to soft horizon falloff -> dark nadir. */
	if (v < 0.28f)
	{
		float t = v / 0.28f;
		r = dn_lerp(zen[0], mid[0], t);
		g = dn_lerp(zen[1], mid[1], t);
		b = dn_lerp(zen[2], mid[2], t);
	}
	else if (v < 0.50f)
	{
		float t = (v - 0.28f) / 0.22f;
		r = dn_lerp(mid[0], hor[0], t);
		g = dn_lerp(mid[1], hor[1], t);
		b = dn_lerp(mid[2], hor[2], t);
	}
	else if (v < 0.62f)
	{
		float t = (v - 0.50f) / 0.12f;
		r = dn_lerp(hor[0], hor[0] * 0.22f, t);
		g = dn_lerp(hor[1], hor[1] * 0.22f, t);
		b = dn_lerp(hor[2], hor[2] * 0.26f, t);
	}
	else
	{
		float t = (v - 0.62f) / 0.38f;
		r = dn_lerp(hor[0] * 0.22f, hor[0] * 0.10f, t);
		g = dn_lerp(hor[1] * 0.22f, hor[1] * 0.10f, t);
		b = dn_lerp(hor[2] * 0.26f, hor[2] * 0.14f, t);
	}
	out_rgba[0] = dn_to_u8(r);
	out_rgba[1] = dn_to_u8(g);
	out_rgba[2] = dn_to_u8(b);
	out_rgba[3] = 255u;
}

void openforge_dn_sample_sun_color(int palette, float hour, float out_rgb[3])
{
	dn_sample_stops(palette, hour, NULL, NULL, NULL, out_rgb, NULL);
}

void openforge_dn_sample_fog(
	int palette,
	float hour,
	float out_rgb[3],
	float *out_density,
	float *out_start,
	float *out_opaque)
{
	float h = dn_wrap_hour(hour);
	uint8_t hor[4], mid[4];
	float day_f, night_f, twi_f, atten;
	float r, g, b;

	openforge_dn_sample_sky_lut(palette, h, 0.50f, hor);
	openforge_dn_sample_sky_lut(palette, h, 0.56f, mid);

	/* Smooth daylight factor: 0 at night (20.5..4.5), 1 during day (9.0..15.5) */
	if (h >= 9.0f && h <= 15.5f)
		day_f = 1.0f;
	else if (h > 4.5f && h < 9.0f)
		day_f = (h - 4.5f) / 4.5f;
	else if (h > 15.5f && h < 20.5f)
		day_f = 1.0f - (h - 15.5f) / 5.0f;
	else
		day_f = 0.0f;
	day_f = day_f * day_f * (3.0f - 2.0f * day_f);
	night_f = 1.0f - day_f;
	twi_f = 4.0f * day_f * night_f; /* peaks at 1.0 around dawn/dusk */
	atten = dn_lerp(0.78f, 0.95f, day_f);

	r = ((0.72f * (float)hor[0] + 0.28f * (float)mid[0]) / 255.0f) * atten;
	g = ((0.72f * (float)hor[1] + 0.28f * (float)mid[1]) / 255.0f) * atten;
	b = ((0.72f * (float)hor[2] + 0.28f * (float)mid[2]) / 255.0f) * atten;

	if (out_rgb)
	{
		out_rgb[0] = dn_clampf(r, 0.0f, 1.0f);
		out_rgb[1] = dn_clampf(g, 0.0f, 1.0f);
		out_rgb[2] = dn_clampf(b, 0.0f, 1.0f);
	}
	if (out_density)
	{
		float base_d = dn_lerp(0.50f, 0.28f, day_f);
		*out_density = dn_clampf(base_d + twi_f * 0.06f, 0.18f, 0.65f);
	}
	if (out_start)
	{
		float base_s = dn_lerp(20.0f, 32.0f, day_f);
		*out_start = base_s - twi_f * 2.0f;
	}
	if (out_opaque)
	{
		float base_o = dn_lerp(200.0f, 300.0f, day_f);
		*out_opaque = base_o - twi_f * 20.0f;
	}
}

void openforge_dn_sun_direction(struct openforge_day_night_state const *dn, float hour, float out_dir[3])
{
	float h = dn_wrap_hour(hour);
	float az = (dn ? dn->orbit_azimuth_deg : 90.0f) * DN_DEG_TO_RAD;
	float tilt = (dn ? dn_clampf(dn->orbit_tilt_deg, 5.0f, 65.0f) : 22.0f) * DN_DEG_TO_RAD;
	/* hour 6 = rising on +east horizon, 12 = zenith tilted south, 18 = setting on -west horizon */
	float orb = ((h - 6.0f) / 24.0f) * (2.0f * DN_PI);
	float lx = (float)cos((double)orb);
	float lz = (float)sin((double)orb);
	float ly = lz * (float)sin((double)tilt);
	float nz = lz * (float)cos((double)tilt);
	float ca = (float)cos((double)az);
	float sa = (float)sin((double)az);
	float x = lx * ca - ly * sa;
	float y = lx * sa + ly * ca;
	float z = nz;
	float len = (float)sqrt((double)(x * x + y * y + z * z));
	if (len < 0.0001f)
	{
		out_dir[0] = 0.0f;
		out_dir[1] = 0.0f;
		out_dir[2] = 1.0f;
		return;
	}
	out_dir[0] = x / len;
	out_dir[1] = y / len;
	out_dir[2] = z / len;
}

static void dn_quat_from_axis_angle(float ax, float ay, float az, float angle_rad, float q[4])
{
	float half = angle_rad * 0.5f;
	float s = (float)sin((double)half);
	float c = (float)cos((double)half);
	float len = (float)sqrt((double)(ax * ax + ay * ay + az * az));
	if (len < 0.0001f)
	{
		q[0] = 0.0f; q[1] = 0.0f; q[2] = 0.0f; q[3] = 1.0f;
		return;
	}
	ax /= len; ay /= len; az /= len;
	q[0] = ax * s;
	q[1] = ay * s;
	q[2] = az * s;
	q[3] = c;
}

static void dn_pack_quat_8byte(float const q[4], uint8_t dst[8])
{
	float len = (float)sqrt((double)(q[0]*q[0] + q[1]*q[1] + q[2]*q[2] + q[3]*q[3]));
	float inv = (len > 0.0001f) ? (1.0f / len) : 1.0f;
	int16_t qi = (int16_t)dn_clampf(q[0] * inv * DN_QUAT_SCALE, -32767.0f, 32767.0f);
	int16_t qj = (int16_t)dn_clampf(q[1] * inv * DN_QUAT_SCALE, -32767.0f, 32767.0f);
	int16_t qk = (int16_t)dn_clampf(q[2] * inv * DN_QUAT_SCALE, -32767.0f, 32767.0f);
	int16_t qw = (int16_t)dn_clampf(q[3] * inv * DN_QUAT_SCALE, -32767.0f, 32767.0f);
	dn_w16(dst + 0, (uint16_t)qi);
	dn_w16(dst + 2, (uint16_t)qj);
	dn_w16(dst + 4, (uint16_t)qk);
	dn_w16(dst + 6, (uint16_t)qw);
}

/* ---------- procedural bitmaps */

void openforge_dn_build_sky_lut_pixels(int palette, uint32_t *out_argb)
{
	int y, x;
	if (!out_argb)
		return;
	for (y = 0; y < OF_DN_LUT_H; y++)
	{
		float v = (float)y / (float)(OF_DN_LUT_H - 1);
		for (x = 0; x < OF_DN_LUT_W; x++)
		{
			float hour = ((float)x / (float)OF_DN_LUT_W) * 24.0f;
			uint8_t rgba[4];
			openforge_dn_sample_sky_lut(palette, hour, v, rgba);
			out_argb[y * OF_DN_LUT_W + x] =
				((uint32_t)rgba[3] << 24) |
				((uint32_t)rgba[0] << 16) |
				((uint32_t)rgba[1] << 8) |
				((uint32_t)rgba[2]);
		}
	}
}

void openforge_dn_build_tod_mask_pixels(int palette, uint32_t *out_argb)
{
	int x;
	if (!out_argb)
		return;
	for (x = 0; x < OF_DN_MASK_W; x++)
	{
		float hour = ((float)x / (float)OF_DN_MASK_W) * 24.0f;
		float alt = (float)sin((double)(((hour - 6.0f) / 24.0f) * 2.0f * DN_PI));
		float star_a = dn_clampf(1.0f - (alt + 0.16f) / 0.36f, 0.0f, 1.0f);
		float sun_a = dn_clampf((alt + 0.08f) / 0.18f, 0.0f, 1.0f);
		float moon_a = dn_clampf((-alt + 0.08f) / 0.22f, 0.0f, 1.0f);
		float day_t = dn_clampf((alt + 0.14f) / 0.34f, 0.0f, 1.0f);
		float day_a = day_t * day_t * (3.0f - 2.0f * day_t);
		float night_a = 1.0f - day_a;
		float twi = 4.0f * day_a * night_a;
		float tint_r = 1.0f;
		float tint_g = dn_lerp(1.0f, 0.74f, twi);
		float tint_b = dn_lerp(1.0f, 0.54f, twi);
		float cloud_rgb[3];
		dn_sample_stops(palette, hour, NULL, NULL, NULL, NULL, cloud_rgb);
		/* Row 0 (v=0.0625): Star visibility mask */
		out_argb[0 * OF_DN_MASK_W + x] = dn_pack_argb(star_a, star_a, star_a, star_a);
		/* Row 1 (v=0.1875): Cloud time-of-day tint */
		out_argb[1 * OF_DN_MASK_W + x] = dn_pack_argb(0.75f, cloud_rgb[0], cloud_rgb[1], cloud_rgb[2]);
		/* Row 2 (v=0.3125): Sun horizon fade */
		out_argb[2 * OF_DN_MASK_W + x] = dn_pack_argb(sun_a, 1.0f, 1.0f, 1.0f);
		/* Row 3 (v=0.4375): Moon visibility */
		out_argb[3 * OF_DN_MASK_W + x] = dn_pack_argb(moon_a, 1.0f, 1.0f, 1.0f);
		/* Row 4 (v=0.5625): Day sky alpha cross-fade + warm twilight tint */
		out_argb[4 * OF_DN_MASK_W + x] = dn_pack_argb(day_a, tint_r, tint_g, tint_b);
		/* Row 5 (v=0.6875): Night sky inverse alpha/intensity fade */
		out_argb[5 * OF_DN_MASK_W + x] = dn_pack_argb(night_a, night_a, night_a, night_a);
		/* Row 6 (v=0.8125): Day sky additive fade (fades RGB to black at night) */
		out_argb[6 * OF_DN_MASK_W + x] = dn_pack_argb(day_a, day_a * tint_r, day_a * tint_g, day_a * tint_b);
		/* Row 7 (v=0.9375): Solid white fallback */
		out_argb[7 * OF_DN_MASK_W + x] = dn_pack_argb(1.0f, 1.0f, 1.0f, 1.0f);
	}
}

static float dn_hash2(int x, int y, int period)
{
	int wx = ((x % period) + period) % period;
	int wy = ((y % period) + period) % period;
	uint32_t h = (uint32_t)(wx * 374761393 + wy * 668265263);
	h = (h ^ (h >> 13)) * 1274126177u;
	h = h ^ (h >> 16);
	return (float)(h & 0xFFFFu) / 65535.0f;
}

static float dn_tile_noise(float u, float v, int freq)
{
	float x = u * (float)freq;
	float y = v * (float)freq;
	int ix = (int)floor((double)x);
	int iy = (int)floor((double)y);
	float fx = x - (float)ix;
	float fy = y - (float)iy;
	float sx = fx * fx * (3.0f - 2.0f * fx);
	float sy = fy * fy * (3.0f - 2.0f * fy);
	float n00 = dn_hash2(ix, iy, freq);
	float n10 = dn_hash2(ix + 1, iy, freq);
	float n01 = dn_hash2(ix, iy + 1, freq);
	float n11 = dn_hash2(ix + 1, iy + 1, freq);
	float nx0 = dn_lerp(n00, n10, sx);
	float nx1 = dn_lerp(n01, n11, sx);
	return dn_lerp(nx0, nx1, sy);
}

void openforge_dn_build_cloud_pixels(uint32_t *out_argb)
{
	int y, x;
	if (!out_argb)
		return;
	for (y = 0; y < OF_DN_CLOUD_SZ; y++)
	{
		float v = (float)y / (float)OF_DN_CLOUD_SZ;
		for (x = 0; x < OF_DN_CLOUD_SZ; x++)
		{
			float u = (float)x / (float)OF_DN_CLOUD_SZ;
			float n =
				dn_tile_noise(u, v, 4) * 0.50f +
				dn_tile_noise(u, v, 8) * 0.28f +
				dn_tile_noise(u, v, 16) * 0.14f +
				dn_tile_noise(u, v, 32) * 0.08f;
			float a = dn_clampf((n - 0.48f) * 2.8f, 0.0f, 0.72f);
			float lum = 0.86f + n * 0.14f;
			out_argb[y * OF_DN_CLOUD_SZ + x] = dn_pack_argb(a, lum, lum, lum);
		}
	}
}

static uint32_t dn_rng_next(uint32_t *state)
{
	*state = (*state * 1664525u + 1013904223u);
	return *state;
}

void openforge_dn_build_star_pixels(uint32_t *out_argb)
{
	uint32_t rng = 0x51A7F00Du;
	int i, total = OF_DN_STAR_SZ * OF_DN_STAR_SZ;
	if (!out_argb)
		return;
	memset(out_argb, 0, (size_t)total * 4u);
	for (i = 0; i < 220; i++)
	{
		int x = (int)(dn_rng_next(&rng) % OF_DN_STAR_SZ);
		int y = (int)(dn_rng_next(&rng) % OF_DN_STAR_SZ);
		float mag = (float)(dn_rng_next(&rng) & 0xFFu) / 255.0f;
		float tint = (float)(dn_rng_next(&rng) & 0xFFu) / 255.0f;
		float br = 0.45f + mag * 0.55f;
		float r = br * (tint > 0.82f ? 1.0f : 0.88f);
		float g = br * (tint < 0.18f ? 0.94f : 0.92f);
		float b = br * (tint < 0.18f ? 1.0f : 0.88f);
		out_argb[y * OF_DN_STAR_SZ + x] = dn_pack_argb(1.0f, r, g, b);
		if (mag > 0.86f)
		{
			int dx, dy;
			for (dy = -1; dy <= 1; dy++)
			{
				for (dx = -1; dx <= 1; dx++)
				{
					int nx, ny;
					if (dx == 0 && dy == 0) continue;
					if (dx != 0 && dy != 0) continue;
					nx = (x + dx + OF_DN_STAR_SZ) % OF_DN_STAR_SZ;
					ny = (y + dy + OF_DN_STAR_SZ) % OF_DN_STAR_SZ;
					out_argb[ny * OF_DN_STAR_SZ + nx] = dn_pack_argb(0.55f, r * 0.55f, g * 0.55f, b * 0.55f);
				}
			}
		}
	}
}

void openforge_dn_build_sun_pixels(uint32_t *out_argb)
{
	int y, x;
	if (!out_argb)
		return;
	for (y = 0; y < OF_DN_DISC_SZ; y++)
	{
		float ny = ((float)y + 0.5f) / (float)OF_DN_DISC_SZ * 2.0f - 1.0f;
		for (x = 0; x < OF_DN_DISC_SZ; x++)
		{
			float nx = ((float)x + 0.5f) / (float)OF_DN_DISC_SZ * 2.0f - 1.0f;
			float d = (float)sqrt((double)(nx * nx + ny * ny));
			float core = dn_clampf(1.0f - (d - 0.18f) / 0.14f, 0.0f, 1.0f);
			float halo = (float)exp((double)(-d * d * 5.2f)) * 0.85f;
			float a = dn_clampf(core + halo, 0.0f, 1.0f);
			float r = 1.0f;
			float g = dn_lerp(0.84f, 1.0f, core);
			float b = dn_lerp(0.58f, 0.96f, core);
			if (d >= 1.0f) a = 0.0f;
			out_argb[y * OF_DN_DISC_SZ + x] = dn_pack_argb(a, r * a, g * a, b * a);
		}
	}
}

void openforge_dn_build_moon_pixels(int palette, uint32_t *out_argb)
{
	struct dn_palette_def const *pd = &s_palettes[(palette >= 0 && palette < OF_DN_PALETTE_COUNT) ? palette : 0];
	int y, x;
	if (!out_argb)
		return;
	for (y = 0; y < OF_DN_DISC_SZ; y++)
	{
		float ny = ((float)y + 0.5f) / (float)OF_DN_DISC_SZ * 2.0f - 1.0f;
		for (x = 0; x < OF_DN_DISC_SZ; x++)
		{
			float nx = ((float)x + 0.5f) / (float)OF_DN_DISC_SZ * 2.0f - 1.0f;
			float d = (float)sqrt((double)(nx * nx + ny * ny));
			float disc = dn_clampf(1.0f - (d - 0.50f) / 0.08f, 0.0f, 1.0f);
			float glow = (float)exp((double)(-d * d * 4.5f)) * 0.25f;
			float crater =
				(dn_tile_noise(nx * 0.5f + 0.5f, ny * 0.5f + 0.5f, 8) - 0.5f) * 0.22f +
				(dn_tile_noise(nx * 0.5f + 0.5f, ny * 0.5f + 0.5f, 16) - 0.5f) * 0.12f;
			float shade = dn_clampf(0.88f + crater - d * 0.18f, 0.45f, 1.0f);
			float a = dn_clampf(disc + glow * (1.0f - disc), 0.0f, 1.0f);
			if (d >= 1.0f) a = 0.0f;
			out_argb[y * OF_DN_DISC_SZ + x] = dn_pack_argb(
				a,
				pd->moon_rgb[0] * shade,
				pd->moon_rgb[1] * shade,
				pd->moon_rgb[2] * shade);
		}
	}
}

static void dn_quat_from_basis_halo(float const fwd[3], float const left[3], float const up[3], float out_q[4])
{
	/* Standard column matrix R = [fwd | left | up] */
	float m00 = fwd[0], m10 = fwd[1], m20 = fwd[2];
	float m01 = left[0], m11 = left[1], m21 = left[2];
	float m02 = up[0], m12 = up[1], m22 = up[2];
	float tr = m00 + m11 + m22;
	float x, y, z, w, s, len, inv;

	if (tr > 0.0f)
	{
		s = (float)sqrt((double)(tr + 1.0f)) * 2.0f;
		w = 0.25f * s;
		x = (m21 - m12) / s;
		y = (m02 - m20) / s;
		z = (m10 - m01) / s;
	}
	else if (m00 > m11 && m00 > m22)
	{
		s = (float)sqrt((double)(1.0f + m00 - m11 - m22)) * 2.0f;
		w = (m21 - m12) / s;
		x = 0.25f * s;
		y = (m01 + m10) / s;
		z = (m02 + m20) / s;
	}
	else if (m11 > m22)
	{
		s = (float)sqrt((double)(1.0f + m11 - m00 - m22)) * 2.0f;
		w = (m02 - m20) / s;
		x = (m01 + m10) / s;
		y = 0.25f * s;
		z = (m12 + m21) / s;
	}
	else
	{
		s = (float)sqrt((double)(1.0f + m22 - m00 - m11)) * 2.0f;
		w = (m10 - m01) / s;
		x = (m02 + m20) / s;
		y = (m12 + m21) / s;
		z = 0.25f * s;
	}

	len = (float)sqrt((double)(x * x + y * y + z * z + w * w));
	inv = (len > 0.0001f) ? (1.0f / len) : 1.0f;
	/* Halo's matrix4x3_rotation_from_quaternion() outputs the transpose of standard M(q),
	   so negate the vector part (conjugate) so (+1,0,0) transforms directly to fwd. */
	out_q[0] = -x * inv;
	out_q[1] = -y * inv;
	out_q[2] = -z * inv;
	out_q[3] =  w * inv;
}

static void dn_orbit_quat_halo(float az_rad, float tilt_rad, float orb_angle, float out_q[4])
{
	float co = (float)cos((double)orb_angle);
	float so = (float)sin((double)orb_angle);
	float ct = (float)cos((double)tilt_rad);
	float st = (float)sin((double)tilt_rad);
	float ca = (float)cos((double)az_rad);
	float sa = (float)sin((double)az_rad);
	float f0[3], l0[3], u0[3];
	float fwd[3], left[3], up[3];

	/* Right-handed great-circle frame matching openforge_dn_sun_direction() exactly */
	f0[0] = co;  f0[1] = so * st; f0[2] = so * ct;
	l0[0] = 0.0f; l0[1] = ct;     l0[2] = -st;
	u0[0] = -so; u0[1] = co * st; u0[2] = co * ct;

	fwd[0]  = f0[0] * ca - f0[1] * sa; fwd[1]  = f0[0] * sa + f0[1] * ca; fwd[2]  = f0[2];
	left[0] = l0[0] * ca - l0[1] * sa; left[1] = l0[0] * sa + l0[1] * ca; left[2] = l0[2];
	up[0]   = u0[0] * ca - u0[1] * sa; up[1]   = u0[0] * sa + u0[1] * ca; up[2]   = u0[2];

	dn_quat_from_basis_halo(fwd, left, up, out_q);
}

static void dn_quat_ensure_continuity(float q[4], float prev_q[4])
{
	float dot = q[0]*prev_q[0] + q[1]*prev_q[1] + q[2]*prev_q[2] + q[3]*prev_q[3];
	if (dot < 0.0f)
	{
		q[0] = -q[0];
		q[1] = -q[1];
		q[2] = -q[2];
		q[3] = -q[3];
	}
}

void openforge_dn_build_orbit_antr_frames(
	struct openforge_day_night_state const *dn,
	int frame_count,
	uint8_t *out_frame_bytes)
{
	int f;
	float start_h = dn ? dn->start_time_hours : 6.5f;
	float az = (dn ? dn->orbit_azimuth_deg : 90.0f) * DN_DEG_TO_RAD;
	float tilt = (dn ? dn_clampf(dn->orbit_tilt_deg, 5.0f, 65.0f) : 22.0f) * DN_DEG_TO_RAD;
	float start_ang = ((start_h - 6.0f) / 24.0f) * (2.0f * DN_PI);
	float prev_sun[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	float prev_star[4] = { 0.0f, 0.0f, 0.0f, 1.0f };

	if (!out_frame_bytes || frame_count <= 0)
		return;

	for (f = 0; f < frame_count; f++)
	{
		float frac = (float)f / (float)frame_count;
		float orb_angle = start_ang + frac * (2.0f * DN_PI);
		float star_angle = frac * (2.0f * DN_PI) * 0.25f;
		float q_sun[4], q_star[4];
		uint8_t *fp = out_frame_bytes + (size_t)f * OF_DN_ANIM_FRAME_SIZE;
		dn_orbit_quat_halo(az, tilt, orb_angle, q_sun);
		dn_quat_from_axis_angle(0.0f, 0.0f, 1.0f, -star_angle, q_star);
		if (f > 0)
		{
			dn_quat_ensure_continuity(q_sun, prev_sun);
			dn_quat_ensure_continuity(q_star, prev_star);
		}
		memcpy(prev_sun, q_sun, sizeof(prev_sun));
		memcpy(prev_star, q_star, sizeof(prev_star));
		dn_pack_quat_8byte(q_sun, fp + 0);
		dn_pack_quat_8byte(q_star, fp + 8);
	}
}

static void dn_build_rig_antr_frames(
	struct openforge_day_night_state const *dn,
	int frame_count,
	uint8_t *out_frame_bytes)
{
	int f;
	float start_h = dn ? dn->start_time_hours : 6.5f;
	float az = (dn ? dn->orbit_azimuth_deg : 90.0f) * DN_DEG_TO_RAD;
	float tilt = (dn ? dn_clampf(dn->orbit_tilt_deg, 5.0f, 65.0f) : 22.0f) * DN_DEG_TO_RAD;
	float start_ang = ((start_h - 6.0f) / 24.0f) * (2.0f * DN_PI);
	float prev_sun[4] = { 0.0f, 0.0f, 0.0f, 1.0f };

	if (!out_frame_bytes || frame_count <= 0)
		return;

	for (f = 0; f < frame_count; f++)
	{
		float frac = (float)f / (float)frame_count;
		float orb_angle = start_ang + frac * (2.0f * DN_PI);
		float q_sun[4];
		dn_orbit_quat_halo(az, tilt, orb_angle, q_sun);
		if (f > 0)
			dn_quat_ensure_continuity(q_sun, prev_sun);
		memcpy(prev_sun, q_sun, sizeof(prev_sun));
		dn_pack_quat_8byte(q_sun, out_frame_bytes + (size_t)f * 8u);
	}
}

static void dn_euler_basis(float yaw_deg, float pitch_deg, float roll_deg, float fwd[3], float left[3], float up[3])
{
	float cy = (float)cos((double)(yaw_deg * DN_DEG_TO_RAD));
	float sy = (float)sin((double)(yaw_deg * DN_DEG_TO_RAD));
	float cp = (float)cos((double)(pitch_deg * DN_DEG_TO_RAD));
	float sp = (float)sin((double)(pitch_deg * DN_DEG_TO_RAD));
	float cr = (float)cos((double)(roll_deg * DN_DEG_TO_RAD));
	float sr = (float)sin((double)(roll_deg * DN_DEG_TO_RAD));

	/* Intrinsic Z (yaw) * Y (pitch) * X (roll) basis columns */
	fwd[0]  =  cy * cp;
	fwd[1]  =  sy * cp;
	fwd[2]  = -sp;

	left[0] =  cy * sp * sr - sy * cr;
	left[1] =  sy * sp * sr + cy * cr;
	left[2] =  cp * sr;

	up[0]   =  cy * sp * cr + sy * sr;
	up[1]   =  sy * sp * cr - cy * sr;
	up[2]   =  cp * cr;
}

void openforge_dn_euler_to_halo_quat(float yaw_deg, float pitch_deg, float roll_deg, float out_q[4])
{
	float fwd[3], left[3], up[3];
	dn_euler_basis(yaw_deg, pitch_deg, roll_deg, fwd, left, up);
	dn_quat_from_basis_halo(fwd, left, up, out_q);
	if (out_q[3] < 0.0f)
	{
		out_q[0] = -out_q[0];
		out_q[1] = -out_q[1];
		out_q[2] = -out_q[2];
		out_q[3] = -out_q[3];
	}
}

void openforge_dn_build_dual_antr_frames(
	struct openforge_day_night_state const *dn,
	int frame_count,
	uint8_t *out_frame_bytes)
{
	int f;
	int spin = (dn && dn->night_sky_spin) ? 1 : 0;
	float start_h = dn ? dn->start_time_hours : 6.5f;
	float az = (dn ? dn->orbit_azimuth_deg : 90.0f) * DN_DEG_TO_RAD;
	float tilt = (dn ? dn_clampf(dn->orbit_tilt_deg, 5.0f, 65.0f) : 22.0f) * DN_DEG_TO_RAD;
	float start_ang = ((start_h - 6.0f) / 24.0f) * (2.0f * DN_PI);
	float bf[3], bl[3], bu[3];
	float prev_night[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	float prev_sun[4] = { 0.0f, 0.0f, 0.0f, 1.0f };

	if (!out_frame_bytes || frame_count <= 0)
		return;

	if (spin)
		dn_euler_basis(dn->night_sky_yaw_deg, dn->night_sky_pitch_deg, dn->night_sky_roll_deg, bf, bl, bu);

	for (f = 0; f < frame_count; f++)
	{
		float frac = (float)f / (float)frame_count;
		float orb_angle = start_ang + frac * (2.0f * DN_PI);
		float q_sun[4];
		uint8_t *fp = out_frame_bytes + (size_t)f * (size_t)(spin ? OF_DN_DUAL_ANIM_FRAME_SIZE_SPIN : OF_DN_DUAL_ANIM_FRAME_SIZE_LOCKED);
		dn_orbit_quat_halo(az, tilt, orb_angle, q_sun);
		if (f > 0)
			dn_quat_ensure_continuity(q_sun, prev_sun);
		memcpy(prev_sun, q_sun, sizeof(prev_sun));
		if (spin)
		{
			float sa = frac * (2.0f * DN_PI);
			float cs = (float)cos((double)sa);
			float ss = (float)sin((double)sa);
			float rf[3], rl[3], ru[3], q_night[4];
			/* World-Z spin applied after base alignment: R_z(sa) * R_base */
			rf[0] = bf[0] * cs - bf[1] * ss; rf[1] = bf[0] * ss + bf[1] * cs; rf[2] = bf[2];
			rl[0] = bl[0] * cs - bl[1] * ss; rl[1] = bl[0] * ss + bl[1] * cs; rl[2] = bl[2];
			ru[0] = bu[0] * cs - bu[1] * ss; ru[1] = bu[0] * ss + bu[1] * cs; ru[2] = bu[2];
			dn_quat_from_basis_halo(rf, rl, ru, q_night);
			if (f > 0)
				dn_quat_ensure_continuity(q_night, prev_night);
			memcpy(prev_night, q_night, sizeof(prev_night));
			dn_pack_quat_8byte(q_night, fp + 0);
			dn_pack_quat_8byte(q_sun, fp + 8);
		}
		else
		{
			dn_pack_quat_8byte(q_sun, fp + 0);
		}
	}
}

/* ---------- procedural mesh builder (uncompressed 68-byte verts + precompiled strip) */

struct dn_mesh_part
{
	uint8_t *verts;      /* vertex_count * 68 bytes */
	uint16_t *indices;   /* index_count uint16_t strip indices */
	int vertex_count;
	int index_count;
	int shader_index;
	int node_index;
};

static void dn_write_vert68(uint8_t *dst, float px, float py, float pz, float nx, float ny, float nz, float u, float v, int node_idx)
{
	memset(dst, 0, 68u);
	dn_wf32(dst + 0x00u, px);
	dn_wf32(dst + 0x04u, py);
	dn_wf32(dst + 0x08u, pz);
	dn_wf32(dst + 0x0Cu, nx);
	dn_wf32(dst + 0x10u, ny);
	dn_wf32(dst + 0x14u, nz);
	/* Binormal & tangent orthogonal fallbacks */
	dn_wf32(dst + 0x18u, 0.0f);
	dn_wf32(dst + 0x1Cu, 1.0f);
	dn_wf32(dst + 0x20u, 0.0f);
	dn_wf32(dst + 0x24u, 1.0f);
	dn_wf32(dst + 0x28u, 0.0f);
	dn_wf32(dst + 0x2Cu, 0.0f);
	dn_wf32(dst + 0x30u, u);
	dn_wf32(dst + 0x34u, v);
	dst[0x38u] = (uint8_t)(node_idx & 0xFF);
	dst[0x39u] = 0u;
	dst[0x3Au] = 0u;
	dst[0x3Bu] = 0u;
	dn_wf32(dst + 0x3Cu, 1.0f);
	dn_wf32(dst + 0x40u, 0.0f);
}

static int dn_build_dome_part(struct dn_mesh_part *out, float radius, int seg_lon, int seg_lat, float max_theta, float u_tile, int use_zero_u, int shader_idx, int node_idx)
{
	int vcnt = (seg_lat + 1) * (seg_lon + 1);
	int icnt = seg_lat * (2 * (seg_lon + 1) + 2) - 2;
	int lat, lon, vi = 0, ii = 0;

	(void)u_tile;
	memset(out, 0, sizeof(*out));
	out->verts = (uint8_t *)malloc((size_t)vcnt * 68u);
	out->indices = (uint16_t *)malloc((size_t)icnt * 2u);
	if (!out->verts || !out->indices)
	{
		free(out->verts);
		free(out->indices);
		memset(out, 0, sizeof(*out));
		return 0;
	}
	for (lat = 0; lat <= seg_lat; lat++)
	{
		float vt = (float)lat / (float)seg_lat;
		float theta = vt * max_theta; /* 0 = zenith (+Z), PI/2 = horizon, PI = nadir (-Z) */
		float st = (float)sin((double)theta);
		float ct = (float)cos((double)theta);
		for (lon = 0; lon <= seg_lon; lon++)
		{
			float ut = (float)lon / (float)seg_lon;
			float phi = ut * (2.0f * DN_PI);
			float x = st * (float)cos((double)phi);
			float y = st * (float)sin((double)phi);
			float z = ct;
			/* Keep vertex UVs strictly in [0, 1] so compress_real_to_int16_clamp preserves them;
			   shader map_u_scale / map_v_scale performs tiling. */
			dn_write_vert68(
				out->verts + (size_t)vi * 68u,
				x * radius, y * radius, z * radius,
				-x, -y, -z,
				use_zero_u ? 0.0f : ut,
				vt,
				node_idx);
			vi++;
		}
	}
	/* Emit inward-facing strip winding (row1 then row0) */
	for (lat = 0; lat < seg_lat; lat++)
	{
		int row0 = lat * (seg_lon + 1);
		int row1 = (lat + 1) * (seg_lon + 1);
		if (lat > 0)
			out->indices[ii++] = (uint16_t)(row1);
		for (lon = 0; lon <= seg_lon; lon++)
		{
			out->indices[ii++] = (uint16_t)(row1 + lon);
			out->indices[ii++] = (uint16_t)(row0 + lon);
		}
		if (lat < seg_lat - 1)
			out->indices[ii++] = (uint16_t)(row0 + seg_lon);
	}
	out->vertex_count = vcnt;
	out->index_count = ii;
	out->shader_index = shader_idx;
	out->node_index = node_idx;
	return 1;
}

static int dn_build_billboard_part(struct dn_mesh_part *out, float cx, float cy, float cz, float half_sz, int shader_idx, int node_idx)
{
	/* Quad at (+X,0,0) or (-X,0,0) facing the origin (0,0,0) */
	float nx = (cx >= 0.0f) ? -1.0f : 1.0f;
	float sy = (cx >= 0.0f) ? 1.0f : -1.0f;
	memset(out, 0, sizeof(*out));
	out->verts = (uint8_t *)malloc(4u * 68u);
	out->indices = (uint16_t *)malloc(4u * 2u);
	if (!out->verts || !out->indices)
	{
		free(out->verts);
		free(out->indices);
		memset(out, 0, sizeof(*out));
		return 0;
	}
	dn_write_vert68(out->verts + 0 * 68u, cx, cy - sy * half_sz, cz + half_sz, nx, 0.0f, 0.0f, 0.0f, 0.0f, node_idx);
	dn_write_vert68(out->verts + 1 * 68u, cx, cy + sy * half_sz, cz + half_sz, nx, 0.0f, 0.0f, 1.0f, 0.0f, node_idx);
	dn_write_vert68(out->verts + 2 * 68u, cx, cy - sy * half_sz, cz - half_sz, nx, 0.0f, 0.0f, 0.0f, 1.0f, node_idx);
	dn_write_vert68(out->verts + 3 * 68u, cx, cy + sy * half_sz, cz - half_sz, nx, 0.0f, 0.0f, 1.0f, 1.0f, node_idx);
	out->indices[0] = 0;
	out->indices[1] = 2;
	out->indices[2] = 1;
	out->indices[3] = 3;
	out->vertex_count = 4;
	out->index_count = 4;
	out->shader_index = shader_idx;
	out->node_index = node_idx;
	return 1;
}

static void dn_free_part(struct dn_mesh_part *p)
{
	if (p)
	{
		free(p->verts);
		free(p->indices);
		memset(p, 0, sizeof(*p));
	}
}

/* ---------- live Monitor preview runtime state */

static struct
{
	int built;
	int active;
	int last_palette;
	int last_extras;
	float last_period;
	float last_start_h;
	float last_az;
	float last_tilt;
	long h_lut_bitm;
	long h_mask_bitm;
	long h_cloud_bitm;
	long h_star_bitm;
	long h_sun_bitm;
	long h_moon_bitm;
	struct bitmap_data *b_lut;
	struct bitmap_data *b_mask;
	struct bitmap_data *b_moon;
	long h_shdr_sky;
	long h_shdr_stars;
	long h_shdr_clouds;
	long h_shdr_sun;
	long h_shdr_moon;
	long h_sky_mod;
	long h_sky_antr;
	long h_sky_tag;
	long h_keep_sky_mod;
	long h_keep_sky_antr;
	long h_keep_sky_tag;
	int keep_built;
	int keep_sky_base_parts;
	short keep_sky_anim_slot;
	struct model_geometry *keep_sky_geoms_mem;
	uint8_t *keep_anim_frame_mem;
	int dual_built;
	long dual_day_sky_idx;
	char dual_night_sky_path[128];
	int dual_extras;
	int dual_palette;
	float dual_period;
	float dual_start_h;
	float dual_az;
	float dual_tilt;
	float dual_day_yaw;
	float dual_day_pitch;
	float dual_day_roll;
	float dual_night_yaw;
	float dual_night_pitch;
	float dual_night_roll;
	int dual_night_spin;
	long h_dual_sky_mod;
	long h_dual_sky_antr;
	long h_dual_sky_tag;
	struct model_node *dual_nodes_mem;
	struct animation *dual_antr_anim;
	uint8_t *dual_anim_frame_mem;
	void *dual_sky_tag_mem;
	uint8_t *dual_anim_maps[64];
	int dual_anim_map_count;
	unsigned int dual_build_gen;
	long h_preview_light_def;
	long h_preview_light_obj;
	long h_preview_boost_light_def;
	long h_preview_boost_light_obj;
	long h_preview_moon_light_def;
	long h_preview_moon_light_obj;
	uint8_t *anim_frame_mem;
	void *shdr_sky_mem;
	void *shdr_stars_mem;
	void *shdr_clouds_mem;
	uint8_t *maps_sky_mem;
	uint8_t *maps_stars_mem;
	uint8_t *maps_clouds_mem;
	struct model_geometry *sky_geoms_mem;
	uint8_t *sky_gparts_mem;
	uint8_t sky_part_templates[5 * 0x68u];
	void *sky_tag_mem;
	void *keep_sky_tag_mem;
	void *preview_light_mem;
	void *preview_boost_light_mem;
	void *preview_moon_light_mem;
	long saved_orig_sky;
	long saved_orig_skies[16];
	int saved_orig_sky_count;
	int has_saved_sky;
	struct render_lighting saved_default_lighting;
	int has_saved_default_lighting;
	float last_light_sun_scale;
	float last_light_moon_scale;
	int has_last_light_scale;
} s_live = { 0 };

static void dn_sync_live_sky_parts(int sky_extras)
{
	int order[5];
	int count = 0, i;
	if (s_live.sky_geoms_mem && s_live.sky_gparts_mem)
	{
		order[count++] = 0; /* sky gradient dome */
		if (sky_extras <= OF_DN_EXTRAS_NO_CLOUDS)
			order[count++] = 1; /* stars */
		if (sky_extras == OF_DN_EXTRAS_ALL)
			order[count++] = 2; /* clouds */
		order[count++] = 3; /* sun disc */
		if (sky_extras <= OF_DN_EXTRAS_NO_CLOUDS)
			order[count++] = 4; /* moon disc */
		for (i = 0; i < count; i++)
		{
			uint8_t *dst = s_live.sky_gparts_mem + (size_t)i * 0x68u;
			memcpy(dst, s_live.sky_part_templates + (size_t)order[i] * 0x68u, 0x68u);
			dst[0x06u] = (uint8_t)(i > 0 ? i - 1 : 0xFF);
			dst[0x07u] = (uint8_t)(i + 1 < count ? i + 1 : 0xFF);
		}
		s_live.sky_geoms_mem[0].parts.count = count;
	}
	if (s_live.keep_sky_geoms_mem)
	{
		s_live.keep_sky_geoms_mem[0].parts.count =
			s_live.keep_sky_base_parts + ((sky_extras <= OF_DN_EXTRAS_NO_CLOUDS) ? 1 : 0);
	}
}

static void dn_set_identity_matrix4x3(real_matrix4x3 *m)
{
	memset(m, 0, sizeof(*m));
	m->scale = 1.0f;
	m->forward.i = 1.0f;
	m->left.j = 1.0f;
	m->up.k = 1.0f;
}

static void dn_write_ce_node_identity_inv(uint8_t *node_9c)
{
	real_matrix4x3 id;
	dn_set_identity_matrix4x3(&id);
	memcpy(node_9c + (size_t)offsetof(struct model_node, runtime_default_inverse_matrix),
		&id, sizeof(id));
}

static void dn_sort_live_model_markers(struct model_marker *markers, int count)
{
	int i, j;
	struct model_marker tmp;
	for (i = 1; i < count; i++)
	{
		tmp = markers[i];
		j = i - 1;
		while (j >= 0 && _stricmp(markers[j].name, tmp.name) > 0)
		{
			markers[j + 1] = markers[j];
			j--;
		}
		markers[j + 1] = tmp;
	}
}

static void dn_sort_ce_model_markers(uint8_t *mkrs_base, int count)
{
	int i, j;
	uint8_t tmp[0x40u];
	for (i = 1; i < count; i++)
	{
		memcpy(tmp, mkrs_base + (size_t)i * 0x40u, 0x40u);
		j = i - 1;
		while (j >= 0 && _stricmp((char const *)(mkrs_base + (size_t)j * 0x40u), (char const *)tmp) > 0)
		{
			memcpy(mkrs_base + (size_t)(j + 1) * 0x40u, mkrs_base + (size_t)j * 0x40u, 0x40u);
			j--;
		}
		memcpy(mkrs_base + (size_t)(j + 1) * 0x40u, tmp, 0x40u);
	}
}

static uint8_t *dn_init_runtime_schi(
	uint8_t *buf,
	uint8_t *maps_buf,
	short blend_fn,
	long map0_bitm,
	float u0_scale,
	float u0_period,
	float u0_phase_sec,
	float v0_period,
	int v0_clamp,
	long map1_bitm,
	float u1_period,
	float u1_phase_sec,
	float v1_offset)
{
	memset(buf, 0, 0x6Cu);
	dn_w16(buf + 0x24u, 6); /* _shader_type_transparent_chicago */
	buf[0x29u] = 0x04u; /* _shader_transparent_flag_two_sided_bit (no backface culling on sky layers) */
	dn_w16(buf + 0x2Cu, (uint16_t)blend_fn);
	dn_w32(buf + 0x38u, 0xFFFFFFFFu); /* lens_flare.group_tag = NONE */
	dn_w32(buf + 0x44u, 0xFFFFFFFFu); /* lens_flare.index = NONE */
	dn_w32(buf + 0x54u, (uint32_t)(map1_bitm != NONE ? 2 : 1));
	*(void **)(buf + 0x58u) = maps_buf;

	memset(maps_buf, 0, 0xDCu * 2u);
	if (v0_clamp == 2)
		dn_w16(maps_buf + 0x00u, 0x000Cu); /* u_clamped | v_clamped */
	else if (v0_clamp)
		dn_w16(maps_buf + 0x00u, 0x0008u); /* _shader_transparent_chicago_map_flag_v_clamped_bit */
	/* Map 0: in shader_transparent_chicago_create(), map[0]'s functions govern combining map[1] onto map[0].
	   _shader_function_multiply == 2 (4 is add). */
	dn_w16(maps_buf + 0x2Cu, (uint16_t)(map1_bitm != NONE ? 2u : 0u));
	dn_w16(maps_buf + 0x2Eu, (uint16_t)(map1_bitm != NONE ? 2u : 0u));
	dn_wf32(maps_buf + 0x54u, u0_scale);
	dn_wf32(maps_buf + 0x58u, u0_scale);
	dn_w32(maps_buf + 0x6Cu, 'bitm');
	dn_w32(maps_buf + 0x78u, (uint32_t)map0_bitm);
	if (u0_period > 0.0f)
	{
		dn_w16(maps_buf + 0xA4u + 0x02u, 6);
		dn_wf32(maps_buf + 0xA4u + 0x04u, u0_period);
		dn_wf32(maps_buf + 0xA4u + 0x08u, u0_phase_sec);
		dn_wf32(maps_buf + 0xA4u + 0x0Cu, 1.0f);
	}
	if (v0_period > 0.0f)
	{
		dn_w16(maps_buf + 0xA4u + 0x12u, 6);
		dn_wf32(maps_buf + 0xA4u + 0x14u, v0_period);
		dn_wf32(maps_buf + 0xA4u + 0x1Cu, 1.0f);
	}

	/* Optional Map 1 (Time-of-day mask or sky tint row — U wraps, scale 0 so every vertex samples current time) */
	if (map1_bitm != NONE)
	{
		uint8_t *m1 = maps_buf + 0xDCu;
		dn_w16(m1 + 0x00u, 0x0008u); /* v clamped only, U wraps cleanly across 24h */
		dn_w16(m1 + 0x2Cu, 0u);
		dn_w16(m1 + 0x2Eu, 0u);
		dn_wf32(m1 + 0x54u, 0.0f);
		dn_wf32(m1 + 0x58u, 0.0f);
		dn_wf32(m1 + 0x60u, v1_offset);
		dn_w32(m1 + 0x6Cu, 'bitm');
		dn_w32(m1 + 0x78u, (uint32_t)map1_bitm);
		dn_w16(m1 + 0xA4u + 0x02u, 6);
		dn_wf32(m1 + 0xA4u + 0x04u, u1_period);
		dn_wf32(m1 + 0xA4u + 0x08u, u1_phase_sec);
		dn_wf32(m1 + 0xA4u + 0x0Cu, 1.0f);
	}
	return buf;
}

static void dn_init_runtime_omni_light_def(uint8_t *ld, float radius)
{
	memset(ld, 0, 0x160u);
	dn_w32(ld + 0x00u, 0x0001u); /* _light_definition_dynamic_bit */
	dn_wf32(ld + 0x04u, radius);
	dn_wf32(ld + 0x08u, 1.0f);
	dn_wf32(ld + 0x0Cu, 1.0f);
	dn_wf32(ld + 0x10u, DN_PI);  /* falloff_angle (omni) */
	dn_wf32(ld + 0x14u, DN_PI);  /* cutoff_angle (omni) */
	dn_wf32(ld + 0x1Cu, -1.0f);  /* runtime_cosine_falloff_angle = -1 -> omni */
	dn_wf32(ld + 0x20u, -1.0f);  /* runtime_cosine_cutoff_angle = -1 -> omni */
	dn_wf32(ld + 0x24u, 1.0f);   /* specular_radius_multiplier */
	dn_wf32(ld + 0x28u, 0.0f);   /* runtime_sine_cutoff_angle */
	dn_wf32(ld + 0x38u, 1.0f);
	dn_wf32(ld + 0x3Cu, 0.0f); dn_wf32(ld + 0x40u, 0.0f); dn_wf32(ld + 0x44u, 0.0f);
	dn_wf32(ld + 0x48u, 1.0f);
	dn_wf32(ld + 0x4Cu, 1.0f); dn_wf32(ld + 0x50u, 0.95f); dn_wf32(ld + 0x54u, 0.85f);
	dn_w32(ld + 0x70u, 0xFFFFFFFFu); /* gel.map */
	dn_w32(ld + 0x88u, 0xFFFFFFFFu); /* gel.secondary_map */
	dn_wf32(ld + 0x90u, 1.0f);       /* gel.yaw_period */
	dn_wf32(ld + 0x98u, 1.0f);       /* gel.roll_period */
	dn_wf32(ld + 0xA0u, 1.0f);       /* gel.pitch_period */
	dn_w32(ld + 0xB8u, 0xFFFFFFFFu); /* lens_flare */
	dn_wf32(ld + 0xF4u, 99999.0f);   /* stays alive during editing */
}

static void dn_build_live_runtime_assets(struct openforge_day_night_state const *dn, long orig_sky_idx)
{
	uint32_t *pix_lut, *pix_mask, *pix_cloud, *pix_star, *pix_sun, *pix_moon;
	float start_phase_sec;
	struct dn_mesh_part parts[5];
	int part_count = 0, p;
	struct model *mdl;
	struct model_node *nodes;
	struct model_marker *markers;
	struct model_marker_instance *m_inst;
	struct model_region *regions;
	struct model_region_permutation *perms;
	struct model_geometry *geoms;
	uint8_t *gparts;
	uint8_t *mshdrs;
	struct animation_graph *ag;
	uint8_t *agnodes;
	struct animation *anim;
	uint8_t *sky_mem;
	uint8_t *sky_anims;
	uint8_t *sky_lights;
	uint8_t *maps_sky, *maps_stars, *maps_clouds, *maps_sun, *maps_moon;
	uint8_t *sh_sun, *sh_moon;
	long orig_flare_idx = NONE;

	if (s_live.built)
		return;

	pix_lut = (uint32_t *)malloc((size_t)(OF_DN_LUT_W * OF_DN_LUT_H) * 4u);
	pix_mask = (uint32_t *)malloc((size_t)(OF_DN_MASK_W * OF_DN_MASK_H) * 4u);
	pix_cloud = (uint32_t *)malloc((size_t)(OF_DN_CLOUD_SZ * OF_DN_CLOUD_SZ) * 4u);
	pix_star = (uint32_t *)malloc((size_t)(OF_DN_STAR_SZ * OF_DN_STAR_SZ) * 4u);
	pix_sun = (uint32_t *)malloc((size_t)(OF_DN_DISC_SZ * OF_DN_DISC_SZ) * 4u);
	pix_moon = (uint32_t *)malloc((size_t)(OF_DN_DISC_SZ * OF_DN_DISC_SZ) * 4u);
	if (!pix_lut || !pix_mask || !pix_cloud || !pix_star || !pix_sun || !pix_moon)
	{
		free(pix_lut); free(pix_mask); free(pix_cloud); free(pix_star); free(pix_sun); free(pix_moon);
		return;
	}

	openforge_dn_build_sky_lut_pixels(dn->palette, pix_lut);
	openforge_dn_build_tod_mask_pixels(dn->palette, pix_mask);
	openforge_dn_build_cloud_pixels(pix_cloud);
	openforge_dn_build_star_pixels(pix_star);
	openforge_dn_build_sun_pixels(pix_sun);
	openforge_dn_build_moon_pixels(dn->palette, pix_moon);

	s_live.h_lut_bitm = openforge_rt_create_a8r8g8b8_bitmap_tag(DN_LUT_BITM_PATH, OF_DN_LUT_W, OF_DN_LUT_H, pix_lut, &s_live.b_lut);
	s_live.h_mask_bitm = openforge_rt_create_a8r8g8b8_bitmap_tag(DN_MASK_BITM_PATH, OF_DN_MASK_W, OF_DN_MASK_H, pix_mask, &s_live.b_mask);
	s_live.h_cloud_bitm = openforge_rt_create_a8r8g8b8_bitmap_tag(DN_CLOUD_BITM_PATH, OF_DN_CLOUD_SZ, OF_DN_CLOUD_SZ, pix_cloud, NULL);
	s_live.h_star_bitm = openforge_rt_create_a8r8g8b8_bitmap_tag(DN_STAR_BITM_PATH, OF_DN_STAR_SZ, OF_DN_STAR_SZ, pix_star, NULL);
	s_live.h_sun_bitm = openforge_rt_create_a8r8g8b8_bitmap_tag(DN_SUN_BITM_PATH, OF_DN_DISC_SZ, OF_DN_DISC_SZ, pix_sun, NULL);
	s_live.h_moon_bitm = openforge_rt_create_a8r8g8b8_bitmap_tag(DN_MOON_BITM_PATH, OF_DN_DISC_SZ, OF_DN_DISC_SZ, pix_moon, &s_live.b_moon);

	free(pix_lut); free(pix_mask); free(pix_cloud); free(pix_star); free(pix_sun); free(pix_moon);

	if (s_live.h_lut_bitm == NONE || s_live.h_sun_bitm == NONE)
		return;

	start_phase_sec = (dn->start_time_hours / 24.0f) * dn->cycle_period_sec;
	{
		float slide_period = dn->cycle_period_sec * DN_SLIDE_PERIOD_SCALE;

		s_live.shdr_sky_mem = openforge_rt_session_calloc(0x6Cu);
		s_live.shdr_stars_mem = openforge_rt_session_calloc(0x6Cu);
		s_live.shdr_clouds_mem = openforge_rt_session_calloc(0x6Cu);
		sh_sun = (uint8_t *)openforge_rt_session_calloc(0x6Cu);
		sh_moon = (uint8_t *)openforge_rt_session_calloc(0x6Cu);
		maps_sky = (uint8_t *)openforge_rt_session_calloc(0xDCu * 2u);
		maps_stars = (uint8_t *)openforge_rt_session_calloc(0xDCu * 2u);
		maps_clouds = (uint8_t *)openforge_rt_session_calloc(0xDCu * 2u);
		maps_sun = (uint8_t *)openforge_rt_session_calloc(0xDCu * 2u);
		maps_moon = (uint8_t *)openforge_rt_session_calloc(0xDCu * 2u);
		if (!s_live.shdr_sky_mem || !s_live.shdr_stars_mem || !s_live.shdr_clouds_mem || !sh_sun || !sh_moon ||
			!maps_sky || !maps_stars || !maps_clouds || !maps_sun || !maps_moon)
			return;

		dn_init_runtime_schi((uint8_t *)s_live.shdr_sky_mem, maps_sky, 0 /* alpha */, s_live.h_lut_bitm, 1.0f, slide_period, start_phase_sec, 0.0f, 1, NONE, 1.0f, 0.0f, 0.0f);
		dn_init_runtime_schi((uint8_t *)s_live.shdr_stars_mem, maps_stars, 3 /* add */, s_live.h_star_bitm, 3.0f, 0.0f, 0.0f, 0.0f, 0, s_live.h_mask_bitm, slide_period, start_phase_sec, 0.0625f);
		dn_init_runtime_schi((uint8_t *)s_live.shdr_clouds_mem, maps_clouds, 0 /* alpha */, s_live.h_cloud_bitm, 2.0f, 34.0f, 0.0f, 39.0f, 0, s_live.h_mask_bitm, slide_period, start_phase_sec, 0.1875f);
		dn_init_runtime_schi(sh_sun, maps_sun, 3 /* add */, s_live.h_sun_bitm, 1.0f, 0.0f, 0.0f, 0.0f, 2, NONE, 1.0f, 0.0f, 0.0f);
		dn_init_runtime_schi(sh_moon, maps_moon, 0 /* alpha */, s_live.h_moon_bitm, 1.0f, 0.0f, 0.0f, 0.0f, 2, NONE, 1.0f, 0.0f, 0.0f);
	}
	s_live.maps_sky_mem = maps_sky;
	s_live.maps_stars_mem = maps_stars;
	s_live.maps_clouds_mem = maps_clouds;

	s_live.h_shdr_sky = forge_append_runtime_tag_instance('schi', 'shdr', NONE, DN_SHDR_SKY_PATH, s_live.shdr_sky_mem);
	s_live.h_shdr_stars = forge_append_runtime_tag_instance('schi', 'shdr', NONE, DN_SHDR_STARS_PATH, s_live.shdr_stars_mem);
	s_live.h_shdr_clouds = forge_append_runtime_tag_instance('schi', 'shdr', NONE, DN_SHDR_CLOUDS_PATH, s_live.shdr_clouds_mem);
	s_live.h_shdr_sun = forge_append_runtime_tag_instance('schi', 'shdr', NONE, DN_SHDR_SUN_PATH, sh_sun);
	s_live.h_shdr_moon = forge_append_runtime_tag_instance('schi', 'shdr', NONE, DN_SHDR_MOON_PATH, sh_moon);

	/* Build 5 sky mesh parts (dome, stars, clouds, sun, moon) */
	memset(parts, 0, sizeof(parts));
	dn_build_dome_part(&parts[part_count++], OF_DN_SKY_RADIUS, 24, 12, DN_PI, 1.0f, 1, 0, 0);
	dn_build_dome_part(&parts[part_count++], OF_DN_SKY_RADIUS * 0.985f, 16, 6, DN_PI * 0.52f, 3.0f, 0, 1, 2);
	dn_build_dome_part(&parts[part_count++], OF_DN_SKY_RADIUS * 0.972f, 16, 6, DN_PI * 0.52f, 2.0f, 0, 2, 0);
	dn_build_billboard_part(&parts[part_count++], 86000.0f, 0.0f, 0.0f, 12500.0f, 3, 1);
	dn_build_billboard_part(&parts[part_count++], -86000.0f, 0.0f, 0.0f, 9500.0f, 4, 1);

	mdl = (struct model *)openforge_rt_session_calloc(sizeof(struct model));
	nodes = (struct model_node *)openforge_rt_session_calloc(3u * sizeof(struct model_node));
	markers = (struct model_marker *)openforge_rt_session_calloc(sizeof(struct model_marker));
	m_inst = (struct model_marker_instance *)openforge_rt_session_calloc(sizeof(struct model_marker_instance));
	regions = (struct model_region *)openforge_rt_session_calloc(sizeof(struct model_region));
	perms = (struct model_region_permutation *)openforge_rt_session_calloc(sizeof(struct model_region_permutation));
	geoms = (struct model_geometry *)openforge_rt_session_calloc(0x30u);
	gparts = (uint8_t *)openforge_rt_session_calloc((size_t)part_count * 0x68u);
	mshdrs = (uint8_t *)openforge_rt_session_calloc(5u * 0x20u);
	if (!mdl || !nodes || !markers || !m_inst || !regions || !perms || !geoms || !gparts || !mshdrs)
	{
		for (p = 0; p < part_count; p++) dn_free_part(&parts[p]);
		return;
	}

	/* Node tree: 0=sky_root, 1=sun_orbit (child), 2=star_dome (sibling of 1) */
	snprintf(nodes[0].name, sizeof(nodes[0].name), "sky_root");
	nodes[0].next_sibling_node_index = NONE;
	nodes[0].first_child_node_index = 1;
	nodes[0].parent_node_index = NONE;
	nodes[0].default_rotation.w = 1.0f;
	dn_set_identity_matrix4x3(&nodes[0].runtime_default_inverse_matrix);

	snprintf(nodes[1].name, sizeof(nodes[1].name), "sun_orbit");
	nodes[1].next_sibling_node_index = 2;
	nodes[1].first_child_node_index = NONE;
	nodes[1].parent_node_index = 0;
	nodes[1].default_rotation.w = 1.0f;
	dn_set_identity_matrix4x3(&nodes[1].runtime_default_inverse_matrix);

	snprintf(nodes[2].name, sizeof(nodes[2].name), "star_dome");
	nodes[2].next_sibling_node_index = NONE;
	nodes[2].first_child_node_index = NONE;
	nodes[2].parent_node_index = 0;
	nodes[2].default_rotation.w = 1.0f;
	dn_set_identity_matrix4x3(&nodes[2].runtime_default_inverse_matrix);

	snprintf(markers[0].name, sizeof(markers[0].name), "sun_flare");
	markers[0].instances.count = 1;
	markers[0].instances.address = m_inst;
	m_inst[0].region_index = 0;
	m_inst[0].permutation_index = 0;
	m_inst[0].node_index = 1;
	m_inst[0].translation.x = 86000.0f;
	m_inst[0].rotation.w = 1.0f;

	snprintf(regions[0].name, sizeof(regions[0].name), "default");
	regions[0].permutations.count = 1;
	regions[0].permutations.address = perms;
	snprintf(perms[0].name, sizeof(perms[0].name), "default");
	for (p = 0; p < 5; p++) perms[0].geometry_indices[p] = 0;

	/* Model shaders */
	{
		long sh_handles[5];
		uint32_t sh_grps[5];
		sh_handles[0] = s_live.h_shdr_sky;    sh_grps[0] = 'schi';
		sh_handles[1] = s_live.h_shdr_stars;  sh_grps[1] = 'schi';
		sh_handles[2] = s_live.h_shdr_clouds; sh_grps[2] = 'schi';
		sh_handles[3] = s_live.h_shdr_sun;    sh_grps[3] = 'schi';
		sh_handles[4] = s_live.h_shdr_moon;   sh_grps[4] = 'schi';
		for (p = 0; p < 5; p++)
		{
			dn_w32(mshdrs + (size_t)p * 0x20u + 0x00u, sh_grps[p]);
			dn_w32(mshdrs + (size_t)p * 0x20u + 0x0Cu, (uint32_t)sh_handles[p]);
		}
	}

	/* Upload parts to hardware vertex/triangle buffers */
	for (p = 0; p < part_count; p++)
	{
		uint8_t *pt = gparts + (size_t)p * 0x68u;
		uint32_t comp_sz = (uint32_t)parts[p].vertex_count * 32u;
		uint32_t idx_sz = (uint32_t)parts[p].index_count * 2u;
		void *hw_verts = openforge_rt_phys_alloc(comp_sz);
		void *hw_tris = openforge_rt_phys_alloc(idx_sz);
		if (hw_verts && hw_tris)
		{
			rasterizer_geometry_compress_vertices(
				_rasterizer_vertex_type_model_uncompressed,
				parts[p].vertex_count,
				hw_verts,
				(long)comp_sz,
				parts[p].verts,
				(long)((uint32_t)parts[p].vertex_count * 68u));
			memcpy(hw_tris, parts[p].indices, idx_sz);
			dn_w16(pt + 0x04u, (uint16_t)parts[p].shader_index);
			pt[0x06u] = (uint8_t)(p > 0 ? p - 1 : 0xFF);
			pt[0x07u] = (uint8_t)(p + 1 < part_count ? p + 1 : 0xFF);
			dn_w16(pt + 0x08u, (uint16_t)parts[p].node_index);
			dn_w16(pt + 0x0Au, 0u);
			dn_wf32(pt + 0x0Cu, 1.0f);
			rasterizer_triangle_buffer_new(
				(struct triangle_buffer *)(pt + 0x44u),
				_triangle_buffer_type_precompiled_strip,
				parts[p].index_count - 2,
				hw_tris);
			rasterizer_vertex_buffer_new(
				(struct vertex_buffer *)(pt + 0x54u),
				_rasterizer_vertex_type_model_compressed,
				parts[p].vertex_count,
				hw_verts,
				(long)comp_sz);
		}
		dn_free_part(&parts[p]);
	}

	memcpy(s_live.sky_part_templates, gparts, 5u * 0x68u);
	s_live.sky_geoms_mem = geoms;
	s_live.sky_gparts_mem = gparts;
	geoms[0].parts.count = part_count;
	geoms[0].parts.address = gparts;
	dn_sync_live_sky_parts(dn->sky_extras);

	mdl->flags = 0;
	mdl->node_list_checksum = 0x0F0F1337u;
	mdl->base_map_scale.i = 1.0f;
	mdl->base_map_scale.j = 1.0f;
	mdl->markers.count = 1;
	mdl->markers.address = markers;
	mdl->nodes.count = 3;
	mdl->nodes.address = nodes;
	mdl->regions.count = 1;
	mdl->regions.address = regions;
	mdl->geometries.count = 1;
	mdl->geometries.address = geoms;
	mdl->shaders.count = 5;
	mdl->shaders.address = mshdrs;
	s_live.h_sky_mod = forge_append_runtime_tag_instance('mode', NONE, NONE, DN_SKY_MOD_PATH, mdl);

	/* Build runtime 'antr' */
	ag = (struct animation_graph *)openforge_rt_session_calloc(sizeof(struct animation_graph));
	agnodes = (uint8_t *)openforge_rt_session_calloc(3u * 0x40u);
	anim = (struct animation *)openforge_rt_session_calloc(sizeof(struct animation));
	s_live.anim_frame_mem = (uint8_t *)openforge_rt_session_calloc((size_t)OF_DN_ANIM_FRAMES * OF_DN_ANIM_FRAME_SIZE);
	if (!ag || !agnodes || !anim || !s_live.anim_frame_mem)
		return;
	snprintf((char *)(agnodes + 0 * 0x40u), 32, "sky_root");
	dn_w16(agnodes + 0 * 0x40u + 0x20u, 0xFFFFu);
	dn_w16(agnodes + 0 * 0x40u + 0x22u, 1u);
	dn_w16(agnodes + 0 * 0x40u + 0x24u, 0xFFFFu);
	snprintf((char *)(agnodes + 1 * 0x40u), 32, "sun_orbit");
	dn_w16(agnodes + 1 * 0x40u + 0x20u, 2u);
	dn_w16(agnodes + 1 * 0x40u + 0x22u, 0xFFFFu);
	dn_w16(agnodes + 1 * 0x40u + 0x24u, 0u);
	snprintf((char *)(agnodes + 2 * 0x40u), 32, "star_dome");
	dn_w16(agnodes + 2 * 0x40u + 0x20u, 0xFFFFu);
	dn_w16(agnodes + 2 * 0x40u + 0x22u, 0xFFFFu);
	dn_w16(agnodes + 2 * 0x40u + 0x24u, 0u);

	openforge_dn_build_orbit_antr_frames(dn, OF_DN_ANIM_FRAMES, s_live.anim_frame_mem);
	snprintf(anim->name, sizeof(anim->name), "orbit");
	anim->type = _animation_overlay;
	anim->frame_count = OF_DN_ANIM_FRAMES;
	anim->frame_size = OF_DN_ANIM_FRAME_SIZE;
	anim->node_list_checksum = 0x0F0F1337u;
	anim->node_count = 3;
	anim->next_animation_index = NONE;
	anim->sound_index = NONE;
	anim->runtime_parent_animation_index = NONE;
	anim->nodes_with_rotation_flags[0] = 0x06u; /* nodes 1 & 2 rotate */
	anim->data.size = (long)(OF_DN_ANIM_FRAMES * OF_DN_ANIM_FRAME_SIZE);
	anim->data.address = s_live.anim_frame_mem;

	ag->nodes.count = 3;
	ag->nodes.address = agnodes;
	ag->animations.count = 1;
	ag->animations.address = anim;
	s_live.h_sky_antr = forge_append_runtime_tag_instance('antr', NONE, NONE, DN_SKY_ANTR_PATH, ag);

	/* Reuse base map's sun lens flare if available */
	if (orig_sky_idx != NONE)
	{
		uint8_t *orig_sk = (uint8_t *)tag_get('sky ', orig_sky_idx);
		if (orig_sk)
		{
			struct tag_block *lb = (struct tag_block *)(orig_sk + 0xC4u);
			if (lb->count > 0 && lb->address)
				orig_flare_idx = (long)dn_r32((uint8_t *)lb->address + 0x0Cu);
		}
	}

	/* Build runtime 'sky ' tag */
	sky_mem = (uint8_t *)openforge_rt_session_calloc(0xD0u);
	sky_anims = (uint8_t *)openforge_rt_session_calloc(0x24u);
	sky_lights = (uint8_t *)openforge_rt_session_calloc(0x74u);
	if (!sky_mem || !sky_anims || !sky_lights)
		return;
	s_live.sky_tag_mem = sky_mem;

	dn_w32(sky_mem + 0x00u, 'mode');
	dn_w32(sky_mem + 0x0Cu, (uint32_t)s_live.h_sky_mod);
	dn_w32(sky_mem + 0x10u, 'antr');
	dn_w32(sky_mem + 0x1Cu, (uint32_t)s_live.h_sky_antr);
	/* Soft neutral fog so dawn/day/dusk/night blend nicely */
	dn_wf32(sky_mem + 0x58u, 0.14f);
	dn_wf32(sky_mem + 0x5Cu, 0.18f);
	dn_wf32(sky_mem + 0x60u, 0.28f);
	dn_wf32(sky_mem + 0x6Cu, 0.35f);
	dn_wf32(sky_mem + 0x70u, 25.0f);
	dn_wf32(sky_mem + 0x74u, 260.0f);
	dn_w32(sky_mem + 0x98u, 0u);
	dn_w32(sky_mem + 0xA4u, 0xFFFFFFFFu);

	dn_w16(sky_anims + 0x00u, 0u);
	dn_wf32(sky_anims + 0x04u, dn->cycle_period_sec);
	dn_w32(sky_mem + 0xB8u, 1u);
	*(void **)(sky_mem + 0xBCu) = sky_anims;

	dn_w32(sky_lights + 0x00u, orig_flare_idx != NONE ? 'lens' : 0u);
	dn_w32(sky_lights + 0x0Cu, (uint32_t)orig_flare_idx);
	snprintf((char *)(sky_lights + 0x10u), 32, "sun_flare");
	dn_w32(sky_lights + 0x4Cu, (dn->lighting_style == OF_DN_LIGHT_DARK_SUN_MOON) ? 0u : 1u);
	dn_wf32(sky_lights + 0x50u, 1.0f);
	dn_wf32(sky_lights + 0x54u, 0.94f);
	dn_wf32(sky_lights + 0x58u, 0.84f);
	dn_wf32(sky_lights + 0x5Cu, (dn->lighting_style == OF_DN_LIGHT_DARK_SUN_MOON) ? 0.0f : 1.0f);
	dn_wf32(sky_lights + 0x68u, 0.8f);
	dn_wf32(sky_lights + 0x6Cu, 0.9f);
	dn_w32(sky_mem + 0xC4u, 1u);
	*(void **)(sky_mem + 0xC8u) = sky_lights;

	s_live.h_sky_tag = forge_append_runtime_tag_instance('sky ', NONE, NONE, DN_SKY_TAG_PATH, sky_mem);

	/* Live preview dynamic Sun, Sun Boost & Moon omni light definitions */
	s_live.preview_light_mem = openforge_rt_session_calloc(0x160u);
	if (s_live.preview_light_mem)
	{
		dn_init_runtime_omni_light_def((uint8_t *)s_live.preview_light_mem, 420.0f);
		s_live.h_preview_light_def = forge_append_runtime_tag_instance('ligh', NONE, NONE, "openforge\\day_night\\preview_sun_light", s_live.preview_light_mem);
	}
	s_live.preview_boost_light_mem = openforge_rt_session_calloc(0x160u);
	if (s_live.preview_boost_light_mem)
	{
		dn_init_runtime_omni_light_def((uint8_t *)s_live.preview_boost_light_mem, 420.0f);
		dn_w32((uint8_t *)s_live.preview_boost_light_mem + 0x00u, 0x0003u); /* dynamic | no_specular */
		s_live.h_preview_boost_light_def = forge_append_runtime_tag_instance('ligh', NONE, NONE, "openforge\\day_night\\preview_sun_boost_light", s_live.preview_boost_light_mem);
	}
	s_live.preview_moon_light_mem = openforge_rt_session_calloc(0x160u);
	if (s_live.preview_moon_light_mem)
	{
		dn_init_runtime_omni_light_def((uint8_t *)s_live.preview_moon_light_mem, 420.0f);
		s_live.h_preview_moon_light_def = forge_append_runtime_tag_instance('ligh', NONE, NONE, "openforge\\day_night\\preview_moon_light", s_live.preview_moon_light_mem);
	}

	s_live.h_preview_light_obj = NONE;
	s_live.h_preview_boost_light_obj = NONE;
	s_live.h_preview_moon_light_obj = NONE;
	s_live.last_palette = dn->palette;
	s_live.last_extras = dn->sky_extras;
	s_live.last_period = dn->cycle_period_sec;
	s_live.last_start_h = dn->start_time_hours;
	s_live.last_az = dn->orbit_azimuth_deg;
	s_live.last_tilt = dn->orbit_tilt_deg;
	s_live.built = 1;
}

static void dn_build_live_keep_sky_assets(struct openforge_day_night_state const *dn, long orig_sky_idx)
{
	uint8_t *orig_sky;
	long orig_mod_idx, orig_ag_idx;
	struct model const *orig_mdl;
	struct model *mdl;
	int old_n, old_m, old_s, old_p, old_a, i;
	struct model_node *nodes;
	struct model_marker *markers;
	struct model_marker_instance *m_inst;
	struct model_region *regions;
	struct model_region_permutation *perms;
	struct model_geometry *geoms;
	uint8_t *gparts;
	uint8_t *mshdrs;
	struct dn_mesh_part moon_part;
	struct animation_graph *ag;
	uint8_t *agnodes;
	struct animation *anims;
	uint8_t *sky_mem;
	uint8_t *sky_anims;
	uint8_t *sky_lights;
	uint32_t checksum;
	struct tag_block *orig_sa, *orig_sl;

	if (s_live.keep_built || !s_live.built || orig_sky_idx == NONE)
		return;
	orig_sky = (uint8_t *)tag_get('sky ', orig_sky_idx);
	if (!orig_sky)
		return;
	orig_mod_idx = (long)dn_r32(orig_sky + 0x0Cu);
	orig_ag_idx = (long)dn_r32(orig_sky + 0x1Cu);
	orig_mdl = (orig_mod_idx != NONE) ? (struct model const *)tag_get('mode', orig_mod_idx) : NULL;
	if (!orig_mdl || orig_mdl->nodes.count <= 0 || orig_mdl->nodes.count >= 63 ||
		orig_mdl->geometries.count <= 0 || orig_mdl->regions.count <= 0)
		return;

	old_n = orig_mdl->nodes.count;
	old_m = orig_mdl->markers.count;
	old_s = orig_mdl->shaders.count;
	{
		struct model_geometry const *g0 = (struct model_geometry const *)orig_mdl->geometries.address;
		old_p = g0 ? g0->parts.count : 0;
		if (!g0 || old_p < 0 || old_p >= 31)
			return;
	}

	checksum = orig_mdl->node_list_checksum ^ 0x0F0F5123u;
	mdl = (struct model *)openforge_rt_session_calloc(sizeof(struct model));
	nodes = (struct model_node *)openforge_rt_session_calloc((size_t)(old_n + 1) * sizeof(struct model_node));
	markers = (struct model_marker *)openforge_rt_session_calloc((size_t)(old_m + 1) * sizeof(struct model_marker));
	m_inst = (struct model_marker_instance *)openforge_rt_session_calloc(sizeof(struct model_marker_instance));
	regions = (struct model_region *)openforge_rt_session_calloc((size_t)orig_mdl->regions.count * sizeof(struct model_region));
	geoms = (struct model_geometry *)openforge_rt_session_calloc((size_t)orig_mdl->geometries.count * sizeof(struct model_geometry));
	gparts = (uint8_t *)openforge_rt_session_calloc((size_t)(old_p + 1) * 0x68u);
	mshdrs = (uint8_t *)openforge_rt_session_calloc((size_t)(old_s + 1) * 0x20u);
	if (!mdl || !nodes || !markers || !m_inst || !regions || !geoms || !gparts || !mshdrs)
		return;

	memcpy(mdl, orig_mdl, sizeof(struct model));
	memcpy(nodes, orig_mdl->nodes.address, (size_t)old_n * sizeof(struct model_node));
	/* Append sun_orbit node as child of node 0 */
	snprintf(nodes[old_n].name, sizeof(nodes[old_n].name), "sun_orbit");
	nodes[old_n].next_sibling_node_index = nodes[0].first_child_node_index;
	nodes[old_n].first_child_node_index = NONE;
	nodes[old_n].parent_node_index = 0;
	nodes[old_n].default_rotation.w = 1.0f;
	dn_set_identity_matrix4x3(&nodes[old_n].runtime_default_inverse_matrix);
	nodes[0].first_child_node_index = (short)old_n;

	if (old_m > 0 && orig_mdl->markers.address)
		memcpy(markers, orig_mdl->markers.address, (size_t)old_m * sizeof(struct model_marker));
	snprintf(markers[old_m].name, sizeof(markers[old_m].name), "sun_orbit_mkr");
	markers[old_m].instances.count = 1;
	markers[old_m].instances.address = m_inst;
	m_inst[0].region_index = 0;
	m_inst[0].permutation_index = 0;
	m_inst[0].node_index = (byte)old_n;
	m_inst[0].translation.x = 86000.0f;
	m_inst[0].rotation.w = 1.0f;
	dn_sort_live_model_markers(markers, old_m + 1);

	memcpy(regions, orig_mdl->regions.address, (size_t)orig_mdl->regions.count * sizeof(struct model_region));
	perms = NULL;
	(void)perms;

	if (old_s > 0 && orig_mdl->shaders.address)
		memcpy(mshdrs, orig_mdl->shaders.address, (size_t)old_s * 0x20u);
	dn_w32(mshdrs + (size_t)old_s * 0x20u + 0x00u, 'schi');
	dn_w32(mshdrs + (size_t)old_s * 0x20u + 0x0Cu, (uint32_t)s_live.h_shdr_moon);

	memcpy(geoms, orig_mdl->geometries.address, (size_t)orig_mdl->geometries.count * sizeof(struct model_geometry));
	if (old_p > 0)
		memcpy(gparts, geoms[0].parts.address, (size_t)old_p * 0x68u);

	/* Append inward-facing Moon billboard part strictly inside the stock sky dome */
	{
		float orig_min_r = 0.0f;
		float moon_r = 12000.0f;
		float moon_half;
		int pi, vi;
		for (pi = 0; pi < old_p; pi++)
		{
			struct vertex_buffer const *vb = (struct vertex_buffer const *)(gparts + (size_t)pi * 0x68u + 0x54u);
			uint32_t stride = 0u;
			int scan_cnt;
			if (!vb->base_address || vb->count <= 0)
				continue;
			if (vb->type == _rasterizer_vertex_type_model_compressed)
				stride = 32u;
			else if (vb->type == _rasterizer_vertex_type_model_uncompressed)
				stride = 68u;
			else
				continue;
			scan_cnt = (vb->count > 256) ? 256 : (int)vb->count;
			for (vi = 0; vi < scan_cnt; vi++)
			{
				uint8_t const *vp = (uint8_t const *)vb->base_address + (size_t)vi * stride;
				float vx, vy, vz, vr;
				memcpy(&vx, vp + 0u, 4u);
				memcpy(&vy, vp + 4u, 4u);
				memcpy(&vz, vp + 8u, 4u);
				vr = (float)sqrt((double)(vx * vx + vy * vy + vz * vz));
				if (vr >= 100.0f && (orig_min_r == 0.0f || vr < orig_min_r))
					orig_min_r = vr;
			}
		}
		if (orig_min_r >= 100.0f)
			moon_r = dn_clampf(orig_min_r * 0.78f, 3000.0f, 82000.0f);
		moon_half = moon_r * (11000.0f / 86000.0f);
		dn_build_billboard_part(&moon_part, -moon_r, 0.0f, 0.0f, moon_half, old_s, old_n);
		if (moon_part.verts)
		{
			float orig_u_scl = orig_mdl->base_map_scale.i;
			float orig_v_scl = orig_mdl->base_map_scale.j;
			if (orig_u_scl <= 0.0001f && orig_u_scl >= -0.0001f) orig_u_scl = 1.0f;
			if (orig_v_scl <= 0.0001f && orig_v_scl >= -0.0001f) orig_v_scl = 1.0f;
			for (vi = 0; vi < moon_part.vertex_count; vi++)
			{
				uint8_t *vp = moon_part.verts + (size_t)vi * 68u;
				float uv[2];
				memcpy(uv, vp + 0x30u, 8u);
				uv[0] /= orig_u_scl;
				uv[1] /= orig_v_scl;
				memcpy(vp + 0x30u, uv, 8u);
			}
		}
	}
	if (moon_part.verts && moon_part.indices)
	{
		uint32_t comp_sz = (uint32_t)moon_part.vertex_count * 32u;
		uint32_t idx_sz = (uint32_t)moon_part.index_count * 2u;
		void *hw_verts = openforge_rt_phys_alloc(comp_sz);
		void *hw_tris = openforge_rt_phys_alloc(idx_sz);
		if (hw_verts && hw_tris)
		{
			uint8_t *pt = gparts + (size_t)old_p * 0x68u;
			rasterizer_geometry_compress_vertices(
				_rasterizer_vertex_type_model_uncompressed,
				moon_part.vertex_count, hw_verts, (long)comp_sz,
				moon_part.verts, (long)((uint32_t)moon_part.vertex_count * 68u));
			memcpy(hw_tris, moon_part.indices, idx_sz);
			dn_w16(pt + 0x04u, (uint16_t)old_s);
			pt[0x06u] = (uint8_t)(old_p > 0 ? old_p - 1 : 0xFF);
			pt[0x07u] = 0xFFu;
			dn_w16(pt + 0x08u, (uint16_t)old_n);
			dn_w16(pt + 0x0Au, 0u);
			dn_wf32(pt + 0x0Cu, 1.0f);
			rasterizer_triangle_buffer_new(
				(struct triangle_buffer *)(pt + 0x44u),
				_triangle_buffer_type_precompiled_strip,
				moon_part.index_count - 2, hw_tris);
			rasterizer_vertex_buffer_new(
				(struct vertex_buffer *)(pt + 0x54u),
				_rasterizer_vertex_type_model_compressed,
				moon_part.vertex_count, hw_verts, (long)comp_sz);
			if (old_p > 0)
				gparts[(size_t)(old_p - 1) * 0x68u + 0x07u] = (uint8_t)old_p;
		}
		dn_free_part(&moon_part);
	}

	s_live.keep_sky_base_parts = old_p;
	s_live.keep_sky_geoms_mem = geoms;
	geoms[0].parts.address = gparts;
	geoms[0].parts.count = old_p + ((dn->sky_extras <= OF_DN_EXTRAS_NO_CLOUDS) ? 1 : 0);

	mdl->node_list_checksum = checksum;
	mdl->nodes.count = old_n + 1;
	mdl->nodes.address = nodes;
	mdl->markers.count = old_m + 1;
	mdl->markers.address = markers;
	mdl->regions.address = regions;
	mdl->geometries.address = geoms;
	mdl->shaders.count = old_s + 1;
	mdl->shaders.address = mshdrs;
	s_live.h_keep_sky_mod = forge_append_runtime_tag_instance('mode', NONE, NONE, DN_KEEP_SKY_MOD_PATH, mdl);

	/* Clone/build matching (old_n + 1)-node animation graph */
	{
		struct animation_graph const *orig_ag = (orig_ag_idx != NONE)
			? (struct animation_graph const *)tag_get('antr', orig_ag_idx) : NULL;
		old_a = (orig_ag && orig_ag->animations.count > 0) ? orig_ag->animations.count : 0;
		ag = (struct animation_graph *)openforge_rt_session_calloc(sizeof(struct animation_graph));
		agnodes = (uint8_t *)openforge_rt_session_calloc((size_t)(old_n + 1) * 0x40u);
		anims = (struct animation *)openforge_rt_session_calloc((size_t)(old_a + 1) * sizeof(struct animation));
		s_live.keep_anim_frame_mem = (uint8_t *)openforge_rt_session_calloc((size_t)OF_DN_ANIM_FRAMES * 8u);
		if (!ag || !agnodes || !anims || !s_live.keep_anim_frame_mem)
			return;
		if (orig_ag)
			memcpy(ag, orig_ag, sizeof(struct animation_graph));
		for (i = 0; i < old_n + 1; i++)
		{
			uint8_t *an = agnodes + (size_t)i * 0x40u;
			snprintf((char *)an, 32, "%s", nodes[i].name);
			dn_w16(an + 0x20u, (uint16_t)nodes[i].next_sibling_node_index);
			dn_w16(an + 0x22u, (uint16_t)nodes[i].first_child_node_index);
			dn_w16(an + 0x24u, (uint16_t)nodes[i].parent_node_index);
		}
		if (old_a > 0 && orig_ag && orig_ag->animations.address)
		{
			memcpy(anims, orig_ag->animations.address, (size_t)old_a * sizeof(struct animation));
			for (i = 0; i < old_a; i++)
			{
				anims[i].node_count = (short)(old_n + 1);
				anims[i].node_list_checksum = checksum;
			}
		}
		dn_build_rig_antr_frames(dn, OF_DN_ANIM_FRAMES, s_live.keep_anim_frame_mem);
		snprintf(anims[old_a].name, sizeof(anims[old_a].name), "sun_orbit");
		anims[old_a].type = _animation_overlay;
		anims[old_a].frame_count = OF_DN_ANIM_FRAMES;
		anims[old_a].frame_size = 8;
		anims[old_a].node_list_checksum = checksum;
		anims[old_a].node_count = (short)(old_n + 1);
		anims[old_a].next_animation_index = NONE;
		anims[old_a].sound_index = NONE;
		anims[old_a].runtime_parent_animation_index = NONE;
		anims[old_a].nodes_with_rotation_flags[old_n >> 5] = 1u << (old_n & 31);
		anims[old_a].data.size = (long)(OF_DN_ANIM_FRAMES * 8u);
		anims[old_a].data.address = s_live.keep_anim_frame_mem;

		ag->nodes.count = old_n + 1;
		ag->nodes.address = agnodes;
		ag->animations.count = old_a + 1;
		ag->animations.address = anims;
		s_live.h_keep_sky_antr = forge_append_runtime_tag_instance('antr', NONE, NONE, DN_KEEP_SKY_ANTR_PATH, ag);
		s_live.keep_sky_anim_slot = (short)old_a;
	}

	/* Clone orig_sky preserving fog, lens flare & existing animations */
	sky_mem = (uint8_t *)openforge_rt_session_calloc(0xD0u);
	if (!sky_mem)
		return;
	memcpy(sky_mem, orig_sky, 0xD0u);
	s_live.keep_sky_tag_mem = sky_mem;
	dn_w32(sky_mem + 0x00u, 'mode');
	dn_w32(sky_mem + 0x0Cu, (uint32_t)s_live.h_keep_sky_mod);
	dn_w32(sky_mem + 0x10u, 'antr');
	dn_w32(sky_mem + 0x1Cu, (uint32_t)s_live.h_keep_sky_antr);

	orig_sa = (struct tag_block *)(orig_sky + 0xB8u);
	sky_anims = (uint8_t *)openforge_rt_session_calloc((size_t)(orig_sa->count + 1) * 0x24u);
	if (sky_anims)
	{
		if (orig_sa->count > 0 && orig_sa->address)
			memcpy(sky_anims, orig_sa->address, (size_t)orig_sa->count * 0x24u);
		dn_w16(sky_anims + (size_t)orig_sa->count * 0x24u + 0x00u, (uint16_t)old_a);
		dn_wf32(sky_anims + (size_t)orig_sa->count * 0x24u + 0x04u, dn->cycle_period_sec);
		dn_w32(sky_mem + 0xB8u, (uint32_t)(orig_sa->count + 1));
		*(void **)(sky_mem + 0xBCu) = sky_anims;
	}

	orig_sl = (struct tag_block *)(orig_sky + 0xC4u);
	if (orig_sl->count > 0 && orig_sl->address)
	{
		sky_lights = (uint8_t *)openforge_rt_session_calloc((size_t)orig_sl->count * 0x74u);
		if (sky_lights)
		{
			int sli;
			memcpy(sky_lights, orig_sl->address, (size_t)orig_sl->count * 0x74u);
			memset(sky_lights + 0x10u, 0, 32u);
			snprintf((char *)(sky_lights + 0x10u), 32, "sun_orbit_mkr");
			if (dn->lighting_style == OF_DN_LIGHT_DARK_SUN_MOON)
			{
				for (sli = 0; sli < orig_sl->count; sli++)
				{
					uint8_t *slo = sky_lights + (size_t)sli * 0x74u;
					dn_w32(slo + 0x4Cu, dn_r32(slo + 0x4Cu) & ~1u);
					dn_wf32(slo + 0x5Cu, 0.0f);
				}
			}
			*(void **)(sky_mem + 0xC8u) = sky_lights;
		}
	}

	s_live.h_keep_sky_tag = forge_append_runtime_tag_instance('sky ', NONE, NONE, DN_KEEP_SKY_TAG_PATH, sky_mem);
	s_live.keep_built = 1;
}

/* ---------- Dual-Sky Cross-Fade helpers (live & CE v609) */

#define DN_DUAL_MAX_PARTS   32
#define DN_DUAL_MAX_SHADERS 32
#define DN_DUAL_NIGHT_RAD   92000.0f
#define DN_DUAL_DAY_RAD     87000.0f
#define DN_DUAL_DISC_RAD    83000.0f

static void dn_mat4x3_from_halo_quat(float const q[4], float const t[3], real_matrix4x3 *out)
{
	float qx = q[0], qy = q[1], qz = q[2], qw = q[3];
	float len2 = qx * qx + qy * qy + qz * qz + qw * qw;
	float s = (len2 > 0.000001f) ? (2.0f / len2) : 0.0f;
	float xs = qx * s, ys = qy * s, zs = qz * s;
	float wx = qw * xs, wy = qw * ys, wz = qw * zs;
	float xx = qx * xs, xy = qx * ys, xz = qx * zs;
	float yy = qy * ys, yz = qy * zs, zz = qz * zs;

	out->scale = 1.0f;
	/* Exact match for Halo CE matrix4x3_rotation_from_quaternion() */
	out->forward.i = 1.0f - (yy + zz);
	out->forward.j = xy - wz;
	out->forward.k = xz + wy;
	out->left.i    = xy + wz;
	out->left.j    = 1.0f - (xx + zz);
	out->left.k    = yz - wx;
	out->up.i      = xz - wy;
	out->up.j      = yz + wx;
	out->up.k      = 1.0f - (xx + yy);
	out->position.x = t[0];
	out->position.y = t[1];
	out->position.z = t[2];
}

static void dn_mat4x3_mul(real_matrix4x3 const *a, real_matrix4x3 const *b, real_matrix4x3 *out)
{
	real_matrix4x3 r;
	r.scale = a->scale * b->scale;
	r.forward.i = a->forward.i * b->forward.i + a->left.i * b->forward.j + a->up.i * b->forward.k;
	r.forward.j = a->forward.j * b->forward.i + a->left.j * b->forward.j + a->up.j * b->forward.k;
	r.forward.k = a->forward.k * b->forward.i + a->left.k * b->forward.j + a->up.k * b->forward.k;
	r.left.i    = a->forward.i * b->left.i    + a->left.i * b->left.j    + a->up.i * b->left.k;
	r.left.j    = a->forward.j * b->left.i    + a->left.j * b->left.j    + a->up.j * b->left.k;
	r.left.k    = a->forward.k * b->left.i    + a->left.k * b->left.j    + a->up.k * b->left.k;
	r.up.i      = a->forward.i * b->up.i      + a->left.i * b->up.j      + a->up.i * b->up.k;
	r.up.j      = a->forward.j * b->up.i      + a->left.j * b->up.j      + a->up.j * b->up.k;
	r.up.k      = a->forward.k * b->up.i      + a->left.k * b->up.j      + a->up.k * b->up.k;
	r.position.x = a->position.x + a->scale * (a->forward.i * b->position.x + a->left.i * b->position.y + a->up.i * b->position.z);
	r.position.y = a->position.y + a->scale * (a->forward.j * b->position.x + a->left.j * b->position.y + a->up.j * b->position.z);
	r.position.z = a->position.z + a->scale * (a->forward.k * b->position.x + a->left.k * b->position.y + a->up.k * b->position.z);
	*out = r;
}

static void dn_xfm_pt(real_matrix4x3 const *m, float in_p[3], float out_p[3])
{
	float x = in_p[0], y = in_p[1], z = in_p[2];
	out_p[0] = m->position.x + m->scale * (m->forward.i * x + m->left.i * y + m->up.i * z);
	out_p[1] = m->position.y + m->scale * (m->forward.j * x + m->left.j * y + m->up.j * z);
	out_p[2] = m->position.z + m->scale * (m->forward.k * x + m->left.k * y + m->up.k * z);
}

static void dn_xfm_vec_norm(real_matrix4x3 const *m, float in_v[3], float out_v[3])
{
	float x = in_v[0], y = in_v[1], z = in_v[2];
	float rx = m->forward.i * x + m->left.i * y + m->up.i * z;
	float ry = m->forward.j * x + m->left.j * y + m->up.j * z;
	float rz = m->forward.k * x + m->left.k * y + m->up.k * z;
	float len = (float)sqrt((double)(rx * rx + ry * ry + rz * rz));
	if (len > 0.0001f) { out_v[0] = rx / len; out_v[1] = ry / len; out_v[2] = rz / len; }
	else { out_v[0] = 0.0f; out_v[1] = 0.0f; out_v[2] = 1.0f; }
}

static void dn_fill_tod_mask_stage(uint8_t *m, float v_offset, float slide_period, float start_phase_sec)
{
	memset(m, 0, 0xDCu);
	dn_w16(m + 0x00u, 0x0008u); /* v clamped only, U wraps cleanly across 24h */
	dn_w16(m + 0x2Cu, 0u);
	dn_w16(m + 0x2Eu, 0u);
	dn_wf32(m + 0x54u, 0.0f);
	dn_wf32(m + 0x58u, 0.0f);
	dn_wf32(m + 0x60u, v_offset);
	dn_w16(m + 0xA4u + 0x02u, 6u);
	dn_wf32(m + 0xA4u + 0x04u, slide_period);
	dn_wf32(m + 0xA4u + 0x08u, start_phase_sec);
	dn_wf32(m + 0xA4u + 0x0Cu, 1.0f);
}

static long dn_find_loaded_tag_by_path(uint32_t group, char const *path)
{
	struct dn_tag_inst_raw
	{
		long group_tag;
		long parent_group_tags[2];
		long tag_index;
		char *name;
		void *base_address;
		unsigned long unused[2];
	};
	long cnt = 0, i;
	struct dn_tag_inst_raw const *inst;
	if (!path || !path[0])
		return NONE;
	inst = (struct dn_tag_inst_raw const *)cache_files_tag_instances(&cnt);
	if (!inst)
		return NONE;
	for (i = 0; i < cnt; i++)
	{
		if ((uint32_t)inst[i].group_tag == group && inst[i].name && _stricmp(inst[i].name, path) == 0)
			return inst[i].tag_index;
	}
	return NONE;
}

static long dn_wrap_live_sky_shader(
	long orig_idx,
	uint32_t orig_grp,
	int role, /* 0 = night, 1 = day */
	float slide_period,
	float start_phase_sec,
	uint32_t *out_grp)
{
	uint8_t const *src;
	uint8_t *def, *maps;
	int blend_fn = 0, orig_cnt = 0, copy_cnt = 0;
	float row_v = 0.5625f;
	char name[96];

	if (out_grp) *out_grp = orig_grp;
	if (orig_idx == NONE)
		return NONE;
	src = (uint8_t const *)tag_get(orig_grp, orig_idx);
	if (!src)
		return orig_idx;

	/* Opaque night sky backdrop sits behind everything untouched */
	if (role == 0 && (orig_grp == 'soso' || orig_grp == 'senv'))
		return orig_idx;

	if (orig_grp == 'schi' || orig_grp == 'scex')
	{
		struct tag_block const *mb = (struct tag_block const *)(src + 0x54u);
		blend_fn = (int)(src[0x2Cu] | (src[0x2Du] << 8));
		/* Energy-preserving cross-fade: alpha-blended night layers stay at full opacity behind day sky */
		if (role == 0 && blend_fn != 3 && blend_fn != 4)
			return orig_idx;
		if (orig_grp == 'scex')
		{
			struct tag_block const *mb2 = (struct tag_block const *)(src + 0x60u);
			if (mb->count <= 0)
				mb = mb2;
			else if (mb->count >= 4 && mb2->count > 0 && mb2->count <= 3)
				mb = mb2;
		}
		orig_cnt = (int)mb->count;
		if (orig_cnt <= 0 || !mb->address)
			return orig_idx;
		if (role == 0 && orig_cnt >= 4)
			return orig_idx;
		copy_cnt = (orig_cnt > 3) ? 3 : orig_cnt;
		if (role == 0) row_v = 0.6875f;
		else row_v = (blend_fn == 3 || blend_fn == 4) ? 0.8125f : 0.5625f;

		def = (uint8_t *)openforge_rt_session_calloc(0x6Cu);
		maps = (uint8_t *)openforge_rt_session_calloc((size_t)(copy_cnt + 1) * 0xDCu);
		if (!def || !maps)
			return orig_idx;
		memcpy(def, src, 0x6Cu);
		def[0x29u] |= 0x04u; /* two-sided */
		dn_w16(def + 0x24u, 6u); /* _shader_type_transparent_chicago */
		dn_w32(def + 0x38u, 0xFFFFFFFFu);
		/* Clear extra_layers so an unwrapped shader cannot bleed through at night */
		dn_w32(def + 0x48u, 0u);
		dn_w32(def + 0x4Cu, 0u);
		dn_w32(def + 0x50u, 0u);
		dn_w32(def + 0x54u, (uint32_t)(copy_cnt + 1));
		*(void **)(def + 0x58u) = maps;
		dn_w32(def + 0x60u, 0u);
		dn_w32(def + 0x64u, 0u);
		dn_w32(def + 0x68u, 0u);

		memcpy(maps, mb->address, (size_t)copy_cnt * 0xDCu);
		/* Set previous last map's combine functions; for opaque multi-map sky domes whose
		   earlier stages all keep alpha = CURRENT (afn=0), replace alpha directly with tod_mask.a
		   so zero-alpha detail/star maps cannot hide the day sky. */
		{
			uint16_t mask_afn = 2u;
			if (role == 1 && blend_fn == 0 && copy_cnt >= 2)
			{
				int mi, all_curr = 1;
				for (mi = 0; mi < copy_cnt - 1; mi++)
				{
					uint16_t a = (uint16_t)(maps[(size_t)mi * 0xDCu + 0x2Eu] |
						(maps[(size_t)mi * 0xDCu + 0x2Fu] << 8));
					if (a != 0u) { all_curr = 0; break; }
				}
				if (all_curr)
					mask_afn = 1u; /* _shader_function_next_map */
			}
			dn_w16(maps + (size_t)(copy_cnt - 1) * 0xDCu + 0x2Cu, 2u);
			dn_w16(maps + (size_t)(copy_cnt - 1) * 0xDCu + 0x2Eu, mask_afn);
		}
		/* Append tod_mask stage */
		{
			uint8_t *m1 = maps + (size_t)copy_cnt * 0xDCu;
			dn_fill_tod_mask_stage(m1, row_v, slide_period, start_phase_sec);
			dn_w32(m1 + 0x6Cu, 'bitm');
			dn_w32(m1 + 0x78u, (uint32_t)s_live.h_mask_bitm);
			if (s_live.dual_anim_map_count < 64)
				s_live.dual_anim_maps[s_live.dual_anim_map_count++] = m1 + 0xA4u;
		}
		if (out_grp) *out_grp = 'schi';
		snprintf(name, sizeof(name), "openforge\\day_night\\dual_rt_%u_%d_%ld",
			s_live.dual_build_gen, role, (long)(orig_idx & 0xFFFF));
		return forge_append_runtime_tag_instance('schi', 'shdr', NONE, name, def);
	}

	if (role == 0 && orig_grp == 'sotr')
	{
		struct tag_block const *mb = (struct tag_block const *)(src + 0x54u);
		int src_cnt, dst_cnt, add_mask, mi;
		blend_fn = (int)(src[0x2Cu] | (src[0x2Du] << 8));
		if (mb->count <= 0 || !mb->address)
			return orig_idx;
		src_cnt = (mb->count > 2) ? 2 : (int)mb->count;
		add_mask = (blend_fn == 3 || blend_fn == 4) ? 1 : 0;
		dst_cnt = src_cnt + add_mask;

		def = (uint8_t *)openforge_rt_session_calloc(0x6Cu);
		maps = (uint8_t *)openforge_rt_session_calloc((size_t)dst_cnt * 0xDCu);
		if (!def || !maps)
			return orig_idx;
		dn_w16(def + 0x24u, 6u);
		def[0x29u] = 0x04u;
		dn_w16(def + 0x2Cu, (uint16_t)blend_fn);
		dn_w32(def + 0x38u, 0xFFFFFFFFu);
		dn_w32(def + 0x54u, (uint32_t)dst_cnt);
		*(void **)(def + 0x58u) = maps;

		for (mi = 0; mi < src_cnt; mi++)
		{
			uint8_t const *sm = (uint8_t const *)mb->address + (size_t)mi * 0x64u;
			uint8_t *dm = maps + (size_t)mi * 0xDCu;
			float u_scale = 1.0f, v_scale = 1.0f;
			long base_bitm;
			memcpy(&u_scale, sm + 0x04u, 4u);
			memcpy(&v_scale, sm + 0x08u, 4u);
			base_bitm = (long)dn_r32(sm + 0x28u);
			if (u_scale <= 0.0001f && u_scale >= -0.0001f) u_scale = 1.0f;
			if (v_scale <= 0.0001f && v_scale >= -0.0001f) v_scale = 1.0f;
			if (mi < src_cnt - 1)
			{
				dn_w16(dm + 0x2Cu, 2u); /* multiply */
				dn_w16(dm + 0x2Eu, 0u);
			}
			else if (add_mask)
			{
				dn_w16(dm + 0x2Cu, 2u);
				dn_w16(dm + 0x2Eu, 2u);
			}
			dn_wf32(dm + 0x54u, u_scale);
			dn_wf32(dm + 0x58u, v_scale);
			dn_w32(dm + 0x6Cu, 'bitm');
			dn_w32(dm + 0x78u, (uint32_t)base_bitm);
			memcpy(dm + 0xA4u, sm + 0x2Cu, 0x38u);
		}
		if (add_mask)
		{
			uint8_t *m1 = maps + (size_t)src_cnt * 0xDCu;
			dn_fill_tod_mask_stage(m1, 0.6875f, slide_period, start_phase_sec);
			dn_w32(m1 + 0x6Cu, 'bitm');
			dn_w32(m1 + 0x78u, (uint32_t)s_live.h_mask_bitm);
			if (s_live.dual_anim_map_count < 64)
				s_live.dual_anim_maps[s_live.dual_anim_map_count++] = m1 + 0xA4u;
		}
		if (out_grp) *out_grp = 'schi';
		snprintf(name, sizeof(name), "openforge\\day_night\\dual_rt_%u_%d_%ld",
			s_live.dual_build_gen, role, (long)(orig_idx & 0xFFFF));
		return forge_append_runtime_tag_instance('schi', 'shdr', NONE, name, def);
	}

	if (role == 1 && (orig_grp == 'soso' || orig_grp == 'senv' || orig_grp == 'sotr'))
	{
		long base_bitm = NONE;
		float u_scale = 1.0f, v_scale = 1.0f;
		uint8_t tex_anim[0x38];
		memset(tex_anim, 0, sizeof(tex_anim));
		if (orig_grp == 'soso')
		{
			memcpy(&u_scale, src + 0x9Cu, 4u);
			memcpy(&v_scale, src + 0xA0u, 4u);
			base_bitm = (long)dn_r32(src + 0xB0u);
			memcpy(tex_anim, src + 0xFCu, 0x38u);
		}
		else if (orig_grp == 'senv')
		{
			base_bitm = (long)dn_r32(src + 0x94u);
		}
		else if (orig_grp == 'sotr')
		{
			struct tag_block const *mb = (struct tag_block const *)(src + 0x54u);
			blend_fn = (int)(src[0x2Cu] | (src[0x2Du] << 8));
			if (mb->count > 0 && mb->address)
			{
				uint8_t const *m0 = (uint8_t const *)mb->address;
				memcpy(&u_scale, m0 + 0x04u, 4u);
				memcpy(&v_scale, m0 + 0x08u, 4u);
				base_bitm = (long)dn_r32(m0 + 0x28u);
				memcpy(tex_anim, m0 + 0x2Cu, 0x38u);
			}
		}
		if (base_bitm == NONE)
			return orig_idx;
		if (u_scale <= 0.0001f && u_scale >= -0.0001f) u_scale = 1.0f;
		if (v_scale <= 0.0001f && v_scale >= -0.0001f) v_scale = 1.0f;
		row_v = (blend_fn == 3 || blend_fn == 4) ? 0.8125f : 0.5625f;

		def = (uint8_t *)openforge_rt_session_calloc(0x6Cu);
		maps = (uint8_t *)openforge_rt_session_calloc(2u * 0xDCu);
		if (!def || !maps)
			return orig_idx;
		dn_w16(def + 0x24u, 6u);
		def[0x29u] = 0x04u;
		dn_w16(def + 0x2Cu, (uint16_t)blend_fn);
		dn_w32(def + 0x38u, 0xFFFFFFFFu);
		dn_w32(def + 0x54u, 2u);
		*(void **)(def + 0x58u) = maps;

		dn_w16(maps + 0x2Cu, 2u);
		dn_w16(maps + 0x2Eu, (orig_grp == 'sotr') ? 2u : 1u);
		dn_wf32(maps + 0x54u, u_scale);
		dn_wf32(maps + 0x58u, v_scale);
		dn_w32(maps + 0x6Cu, 'bitm');
		dn_w32(maps + 0x78u, (uint32_t)base_bitm);
		memcpy(maps + 0xA4u, tex_anim, 0x38u);

		{
			uint8_t *m1 = maps + 0xDCu;
			dn_fill_tod_mask_stage(m1, row_v, slide_period, start_phase_sec);
			dn_w32(m1 + 0x6Cu, 'bitm');
			dn_w32(m1 + 0x78u, (uint32_t)s_live.h_mask_bitm);
			if (s_live.dual_anim_map_count < 64)
				s_live.dual_anim_maps[s_live.dual_anim_map_count++] = m1 + 0xA4u;
		}
		if (out_grp) *out_grp = 'schi';
		snprintf(name, sizeof(name), "openforge\\day_night\\dual_rt_%u_%d_%ld",
			s_live.dual_build_gen, role, (long)(orig_idx & 0xFFFF));
		return forge_append_runtime_tag_instance('schi', 'shdr', NONE, name, def);
	}
	return orig_idx;
}

static int dn_extract_live_model_parts(
	struct model const *src_mdl,
	int target_node,
	float target_radius,
	int shdr_offset,
	int max_local_shdrs,
	struct dn_mesh_part *out_parts,
	int max_parts,
	float *io_max_u,
	float *io_max_v)
{
	struct real_orientation orients[MAXIMUM_NODES_PER_ANIMATION];
	real_matrix4x3 mats[MAXIMUM_NODES_PER_ANIMATION];
	int seen_geom[64];
	int seen_cnt = 0;
	int node_cnt, out_cnt = 0, r, sgi, pi, vi;
	float u_scl, v_scl, max_r = 0.0f;

	if (!src_mdl || !out_parts || max_parts <= 0 || max_local_shdrs <= 0 || src_mdl->geometries.count <= 0)
		return 0;
	node_cnt = (src_mdl->nodes.count > MAXIMUM_NODES_PER_ANIMATION)
		? MAXIMUM_NODES_PER_ANIMATION
		: (int)src_mdl->nodes.count;
	if (node_cnt <= 0)
		return 0;

	model_get_node_orientations((struct model *)src_mdl, orients);
	model_node_matrices_from_orientations(
		(struct model *)src_mdl, mats, orients,
		global_origin3d, global_forward3d, global_up3d);

	/* Collect unique highest-LOD geometry index from every region in painter's order */
	if (src_mdl->regions.count > 0 && src_mdl->regions.address)
	{
		for (r = 0; r < src_mdl->regions.count && seen_cnt < 64; r++)
		{
			struct model_region const *reg = &((struct model_region const *)src_mdl->regions.address)[r];
			int g_idx = -1, k, dup = 0;
			if (reg->permutations.count > 0 && reg->permutations.address)
			{
				struct model_region_permutation const *p0 = (struct model_region_permutation const *)reg->permutations.address;
				if (p0->geometry_indices[4] >= 0 && p0->geometry_indices[4] < src_mdl->geometries.count)
					g_idx = p0->geometry_indices[4];
				else if (p0->geometry_indices[0] >= 0 && p0->geometry_indices[0] < src_mdl->geometries.count)
					g_idx = p0->geometry_indices[0];
			}
			if (g_idx < 0 || g_idx >= src_mdl->geometries.count)
				continue;
			for (k = 0; k < seen_cnt; k++)
			{
				if (seen_geom[k] == g_idx) { dup = 1; break; }
			}
			if (!dup)
				seen_geom[seen_cnt++] = g_idx;
		}
	}
	if (seen_cnt <= 0)
		seen_geom[seen_cnt++] = 0;

	u_scl = src_mdl->base_map_scale.i;
	v_scl = src_mdl->base_map_scale.j;
	if (u_scl <= 0.0001f && u_scl >= -0.0001f) u_scl = 1.0f;
	if (v_scl <= 0.0001f && v_scl >= -0.0001f) v_scl = 1.0f;

	for (sgi = 0; sgi < seen_cnt && out_cnt < max_parts; sgi++)
	{
		struct model_geometry const *geo = &((struct model_geometry const *)src_mdl->geometries.address)[seen_geom[sgi]];
		for (pi = 0; pi < geo->parts.count && out_cnt < max_parts; pi++)
		{
			uint8_t const *pt = (uint8_t const *)geo->parts.address + (size_t)pi * 0x68u;
			int16_t orig_si = (int16_t)(pt[0x04u] | (pt[0x05u] << 8));
			int local_si = (orig_si >= 0 ? orig_si : 0);
			struct triangle_buffer const *tb = (struct triangle_buffer const *)(pt + 0x44u);
			struct vertex_buffer const *vb = (struct vertex_buffer const *)(pt + 0x54u);
			int vcnt, icnt;
			uint8_t *verts;
			uint16_t *inds;
			if (local_si >= max_local_shdrs)
				continue;
			if (!vb->base_address || !tb->base_address || vb->count <= 0 || tb->count <= 0)
				continue;
			vcnt = (int)vb->count;
			icnt = (int)tb->count + 2;
			verts = (uint8_t *)calloc((size_t)vcnt, 68u);
			inds = (uint16_t *)malloc((size_t)icnt * 2u);
			if (!verts || !inds)
			{
				free(verts);
				free(inds);
				continue;
			}
			if (vb->type == _rasterizer_vertex_type_model_compressed)
			{
				rasterizer_geometry_uncompress_vertices(
					_rasterizer_vertex_type_model_compressed,
					vcnt, verts, (long)((uint32_t)vcnt * 68u),
					(void *)vb->base_address, (long)((uint32_t)vcnt * 32u));
			}
			else if (vb->type == _rasterizer_vertex_type_model_uncompressed)
			{
				memcpy(verts, vb->base_address, (size_t)vcnt * 68u);
			}
			else
			{
				free(verts);
				free(inds);
				continue;
			}
			memcpy(inds, tb->base_address, (size_t)icnt * 2u);
			for (vi = 0; vi < vcnt; vi++)
			{
				uint8_t *vp = verts + (size_t)vi * 68u;
				float pos[3], nrm[3], bnm[3], tng[3], uv[2], r;
				int16_t n0 = (int16_t)(vp[0x38u] | (vp[0x39u] << 8));
				real_matrix4x3 const *m = &mats[(n0 >= 0 && n0 < node_cnt) ? n0 : 0];
				memcpy(pos, vp + 0x00u, 12u);
				memcpy(nrm, vp + 0x0Cu, 12u);
				memcpy(bnm, vp + 0x18u, 12u);
				memcpy(tng, vp + 0x24u, 12u);
				memcpy(uv, vp + 0x30u, 8u);
				dn_xfm_pt(m, pos, pos);
				dn_xfm_vec_norm(m, nrm, nrm);
				dn_xfm_vec_norm(m, bnm, bnm);
				dn_xfm_vec_norm(m, tng, tng);
				uv[0] *= u_scl;
				uv[1] *= v_scl;
				if ((float)fabs((double)uv[0]) > *io_max_u) *io_max_u = (float)fabs((double)uv[0]);
				if ((float)fabs((double)uv[1]) > *io_max_v) *io_max_v = (float)fabs((double)uv[1]);
				r = (float)sqrt((double)(pos[0] * pos[0] + pos[1] * pos[1] + pos[2] * pos[2]));
				if (r > max_r) max_r = r;
				memcpy(vp + 0x00u, pos, 12u);
				memcpy(vp + 0x0Cu, nrm, 12u);
				memcpy(vp + 0x18u, bnm, 12u);
				memcpy(vp + 0x24u, tng, 12u);
				memcpy(vp + 0x30u, uv, 8u);
				dn_w16(vp + 0x38u, (uint16_t)target_node);
				dn_w16(vp + 0x3Au, 0u);
				dn_wf32(vp + 0x3Cu, 1.0f);
				dn_wf32(vp + 0x40u, 0.0f);
			}
			out_parts[out_cnt].verts = verts;
			out_parts[out_cnt].indices = inds;
			out_parts[out_cnt].vertex_count = vcnt;
			out_parts[out_cnt].index_count = icnt;
			out_parts[out_cnt].shader_index = (orig_si >= 0 ? orig_si : 0) + shdr_offset;
			out_parts[out_cnt].node_index = target_node;
			out_cnt++;
		}
	}

	if (max_r > 1.0f)
	{
		float s = target_radius / max_r;
		for (pi = 0; pi < out_cnt; pi++)
		{
			for (vi = 0; vi < out_parts[pi].vertex_count; vi++)
			{
				uint8_t *vp = out_parts[pi].verts + (size_t)vi * 68u;
				float pos[3];
				memcpy(pos, vp + 0x00u, 12u);
				pos[0] *= s; pos[1] *= s; pos[2] *= s;
				memcpy(vp + 0x00u, pos, 12u);
			}
		}
	}
	return out_cnt;
}

static void dn_update_dual_rotations_in_place(struct openforge_day_night_state const *dn)
{
	float q_night[4], q_day[4];
	int spin = dn->night_sky_spin ? 1 : 0;

	if (s_live.dual_nodes_mem)
	{
		openforge_dn_euler_to_halo_quat(dn->night_sky_yaw_deg, dn->night_sky_pitch_deg, dn->night_sky_roll_deg, q_night);
		openforge_dn_euler_to_halo_quat(dn->day_sky_yaw_deg, dn->day_sky_pitch_deg, dn->day_sky_roll_deg, q_day);
		s_live.dual_nodes_mem[1].default_rotation.v.i = q_night[0];
		s_live.dual_nodes_mem[1].default_rotation.v.j = q_night[1];
		s_live.dual_nodes_mem[1].default_rotation.v.k = q_night[2];
		s_live.dual_nodes_mem[1].default_rotation.w = q_night[3];
		s_live.dual_nodes_mem[2].default_rotation.v.i = q_day[0];
		s_live.dual_nodes_mem[2].default_rotation.v.j = q_day[1];
		s_live.dual_nodes_mem[2].default_rotation.v.k = q_day[2];
		s_live.dual_nodes_mem[2].default_rotation.w = q_day[3];
	}
	if (s_live.dual_antr_anim && s_live.dual_anim_frame_mem)
	{
		int fsz = spin ? OF_DN_DUAL_ANIM_FRAME_SIZE_SPIN : OF_DN_DUAL_ANIM_FRAME_SIZE_LOCKED;
		s_live.dual_antr_anim->frame_size = (short)fsz;
		s_live.dual_antr_anim->nodes_with_rotation_flags[0] = spin ? 0x0Au : 0x08u; /* node 1 & 3, or node 3 only */
		s_live.dual_antr_anim->data.size = (long)(OF_DN_ANIM_FRAMES * fsz);
		openforge_dn_build_dual_antr_frames(dn, OF_DN_ANIM_FRAMES, s_live.dual_anim_frame_mem);
	}
}

static void dn_build_live_dual_sky_assets(struct openforge_day_night_state const *dn, long day_sky_idx)
{
	struct dn_mesh_part parts[DN_DUAL_MAX_PARTS];
	long shdr_ids[DN_DUAL_MAX_SHADERS];
	uint32_t shdr_grps[DN_DUAL_MAX_SHADERS];
	int part_count = 0, shdr_count = 0, i, p;
	float max_u = 1.0f, max_v = 1.0f;
	float slide_period, start_phase_sec;
	long night_sky_idx = NONE;
	long orig_flare_idx = NONE;
	struct model const *night_mdl = NULL, *day_mdl = NULL;
	uint8_t const *day_sky = NULL, *night_sky = NULL;
	struct model *mdl;
	struct model_node *nodes;
	struct model_marker *markers;
	struct model_marker_instance *m_inst;
	struct model_region *regions;
	struct model_region_permutation *perms;
	struct model_geometry *geoms;
	uint8_t *gparts, *mshdrs;
	struct animation_graph *ag;
	uint8_t *agnodes, *sky_mem, *sky_anims, *sky_lights;
	struct animation *anim;
	char name[96];

	if (!s_live.built || s_live.h_mask_bitm == NONE || s_live.h_sun_bitm == NONE)
		return;

	s_live.dual_build_gen++;
	s_live.dual_anim_map_count = 0;
	memset(parts, 0, sizeof(parts));
	slide_period = dn->cycle_period_sec * DN_SLIDE_PERIOD_SCALE;
	start_phase_sec = (dn->start_time_hours / 24.0f) * dn->cycle_period_sec;

	if (day_sky_idx != NONE)
	{
		day_sky = (uint8_t const *)tag_get('sky ', day_sky_idx);
		if (day_sky)
		{
			long dm = (long)dn_r32(day_sky + 0x0Cu);
			struct tag_block const *lb = (struct tag_block const *)(day_sky + 0xC4u);
			if (dm != NONE)
				day_mdl = (struct model const *)tag_get('mode', dm);
			if (lb->count > 0 && lb->address)
				orig_flare_idx = (long)dn_r32((uint8_t const *)lb->address + 0x0Cu);
		}
	}

	if (dn->night_sky_tag_path[0])
	{
		night_sky_idx = dn_find_loaded_tag_by_path('sky ', dn->night_sky_tag_path);
		if (night_sky_idx == NONE)
		{
			uint32_t actual = 'sky ';
			night_sky_idx = forge_resolve_engine_tag('sky ', dn->night_sky_tag_path, &actual);
		}
		if (night_sky_idx != NONE)
		{
			night_sky = (uint8_t const *)tag_get('sky ', night_sky_idx);
			if (night_sky)
			{
				long nm = (long)dn_r32(night_sky + 0x0Cu);
				if (nm != NONE)
					night_mdl = (struct model const *)tag_get('mode', nm);
			}
		}
	}

	/* 1. Night Sky shell (Node 1, R = 92,000) */
	if (night_mdl && night_mdl->shaders.count > 0 && night_mdl->shaders.address)
	{
		int n_off = shdr_count;
		int max_n_shdrs = (DN_DUAL_MAX_SHADERS - 2) / 2;
		int max_n_parts = (DN_DUAL_MAX_PARTS - 2) / 2;
		int n_added = 0;
		for (i = 0; i < night_mdl->shaders.count && n_added < max_n_shdrs && shdr_count < DN_DUAL_MAX_SHADERS - 2; i++)
		{
			uint8_t const *sr = (uint8_t const *)night_mdl->shaders.address + (size_t)i * 0x20u;
			uint32_t grp = dn_r32(sr + 0x00u), wgrp = grp;
			long sidx = (long)dn_r32(sr + 0x0Cu);
			shdr_ids[shdr_count] = dn_wrap_live_sky_shader(sidx, grp, 0, slide_period, start_phase_sec, &wgrp);
			shdr_grps[shdr_count] = wgrp;
			shdr_count++;
			n_added++;
		}
		part_count += dn_extract_live_model_parts(
			night_mdl, 1, DN_DUAL_NIGHT_RAD, n_off, n_added,
			&parts[part_count], max_n_parts, &max_u, &max_v);
	}
	else
	{
		/* Procedural deep-indigo night sky + stars backdrop */
		long h_night_sh = NONE;
		uint8_t *sh_n = (uint8_t *)openforge_rt_session_calloc(0x6Cu);
		uint8_t *m_n = (uint8_t *)openforge_rt_session_calloc(0xDCu);
		if (sh_n && m_n && s_live.h_lut_bitm != NONE)
		{
			dn_init_runtime_schi(sh_n, m_n, 0, s_live.h_lut_bitm, 1.0f, 0.0f, 0.0f, 0.0f, 1, NONE, 1.0f, 0.0f, 0.0f);
			snprintf(name, sizeof(name), "openforge\\day_night\\dual_pnight_%u", s_live.dual_build_gen);
			h_night_sh = forge_append_runtime_tag_instance('schi', 'shdr', NONE, name, sh_n);
		}
		if (h_night_sh != NONE && shdr_count + 2 < DN_DUAL_MAX_SHADERS)
		{
			shdr_ids[shdr_count] = h_night_sh;
			shdr_grps[shdr_count] = 'schi';
			dn_build_dome_part(&parts[part_count++], DN_DUAL_NIGHT_RAD, 20, 10, DN_PI, 1.0f, 1, shdr_count, 1);
			shdr_count++;
			if (s_live.h_shdr_stars != NONE)
			{
				shdr_ids[shdr_count] = s_live.h_shdr_stars;
				shdr_grps[shdr_count] = 'schi';
				dn_build_dome_part(&parts[part_count++], DN_DUAL_NIGHT_RAD * 0.985f, 16, 6, DN_PI * 0.52f, 3.0f, 0, shdr_count, 1);
				shdr_count++;
			}
		}
	}

	/* 2. Day Sky shell (Node 2, R = 87,000) */
	if (day_mdl && day_mdl->shaders.count > 0 && day_mdl->shaders.address)
	{
		int d_off = shdr_count;
		int max_d_parts = DN_DUAL_MAX_PARTS - 2 - part_count;
		int d_added = 0;
		for (i = 0; i < day_mdl->shaders.count && shdr_count < DN_DUAL_MAX_SHADERS - 2; i++)
		{
			uint8_t const *sr = (uint8_t const *)day_mdl->shaders.address + (size_t)i * 0x20u;
			uint32_t grp = dn_r32(sr + 0x00u), wgrp = grp;
			long sidx = (long)dn_r32(sr + 0x0Cu);
			shdr_ids[shdr_count] = dn_wrap_live_sky_shader(sidx, grp, 1, slide_period, start_phase_sec, &wgrp);
			shdr_grps[shdr_count] = wgrp;
			shdr_count++;
			d_added++;
		}
		if (max_d_parts > 0 && d_added > 0)
		{
			part_count += dn_extract_live_model_parts(
				day_mdl, 2, DN_DUAL_DAY_RAD, d_off, d_added,
				&parts[part_count], max_d_parts, &max_u, &max_v);
		}
	}

	/* 3. Orbiting Sun & Moon discs (Node 3, R = 83,000) */
	if (shdr_count + 2 <= DN_DUAL_MAX_SHADERS && part_count + 2 <= DN_DUAL_MAX_PARTS)
	{
		int sun_si = shdr_count;
		shdr_ids[shdr_count] = s_live.h_shdr_sun;
		shdr_grps[shdr_count] = 'schi';
		shdr_count++;
		dn_build_billboard_part(&parts[part_count++], DN_DUAL_DISC_RAD, 0.0f, 0.0f, 12000.0f, sun_si, 3);
		if (dn->sky_extras <= OF_DN_EXTRAS_NO_CLOUDS)
		{
			int moon_si = shdr_count;
			shdr_ids[shdr_count] = s_live.h_shdr_moon;
			shdr_grps[shdr_count] = 'schi';
			shdr_count++;
			dn_build_billboard_part(&parts[part_count++], -DN_DUAL_DISC_RAD, 0.0f, 0.0f, 9200.0f, moon_si, 3);
		}
	}

	if (part_count <= 0 || shdr_count <= 0)
		return;

	/* Normalize merged UVs into [-1, 1] via model->base_map_scale before vertex compression */
	for (p = 0; p < part_count; p++)
	{
		int vi;
		for (vi = 0; vi < parts[p].vertex_count; vi++)
		{
			uint8_t *vp = parts[p].verts + (size_t)vi * 68u;
			float uv[2];
			memcpy(uv, vp + 0x30u, 8u);
			uv[0] /= max_u;
			uv[1] /= max_v;
			memcpy(vp + 0x30u, uv, 8u);
		}
	}

	mdl = (struct model *)openforge_rt_session_calloc(sizeof(struct model));
	nodes = (struct model_node *)openforge_rt_session_calloc(4u * sizeof(struct model_node));
	markers = (struct model_marker *)openforge_rt_session_calloc(sizeof(struct model_marker));
	m_inst = (struct model_marker_instance *)openforge_rt_session_calloc(sizeof(struct model_marker_instance));
	regions = (struct model_region *)openforge_rt_session_calloc(sizeof(struct model_region));
	perms = (struct model_region_permutation *)openforge_rt_session_calloc(sizeof(struct model_region_permutation));
	geoms = (struct model_geometry *)openforge_rt_session_calloc(0x30u);
	gparts = (uint8_t *)openforge_rt_session_calloc((size_t)part_count * 0x68u);
	mshdrs = (uint8_t *)openforge_rt_session_calloc((size_t)shdr_count * 0x20u);
	if (!mdl || !nodes || !markers || !m_inst || !regions || !perms || !geoms || !gparts || !mshdrs)
	{
		for (p = 0; p < part_count; p++) dn_free_part(&parts[p]);
		return;
	}

	snprintf(nodes[0].name, sizeof(nodes[0].name), "sky_root");
	nodes[0].next_sibling_node_index = NONE;
	nodes[0].first_child_node_index = 1;
	nodes[0].parent_node_index = NONE;
	nodes[0].default_rotation.w = 1.0f;
	dn_set_identity_matrix4x3(&nodes[0].runtime_default_inverse_matrix);

	snprintf(nodes[1].name, sizeof(nodes[1].name), "night_sky_root");
	nodes[1].next_sibling_node_index = 2;
	nodes[1].first_child_node_index = NONE;
	nodes[1].parent_node_index = 0;
	nodes[1].default_rotation.w = 1.0f;
	dn_set_identity_matrix4x3(&nodes[1].runtime_default_inverse_matrix);

	snprintf(nodes[2].name, sizeof(nodes[2].name), "day_sky_root");
	nodes[2].next_sibling_node_index = 3;
	nodes[2].first_child_node_index = NONE;
	nodes[2].parent_node_index = 0;
	nodes[2].default_rotation.w = 1.0f;
	dn_set_identity_matrix4x3(&nodes[2].runtime_default_inverse_matrix);

	snprintf(nodes[3].name, sizeof(nodes[3].name), "sun_orbit");
	nodes[3].next_sibling_node_index = NONE;
	nodes[3].first_child_node_index = NONE;
	nodes[3].parent_node_index = 0;
	nodes[3].default_rotation.w = 1.0f;
	dn_set_identity_matrix4x3(&nodes[3].runtime_default_inverse_matrix);

	snprintf(markers[0].name, sizeof(markers[0].name), "sun_flare");
	markers[0].instances.count = 1;
	markers[0].instances.address = m_inst;
	m_inst[0].region_index = 0;
	m_inst[0].permutation_index = 0;
	m_inst[0].node_index = 3;
	m_inst[0].translation.x = DN_DUAL_DISC_RAD;
	m_inst[0].rotation.w = 1.0f;

	snprintf(regions[0].name, sizeof(regions[0].name), "default");
	regions[0].permutations.count = 1;
	regions[0].permutations.address = perms;
	snprintf(perms[0].name, sizeof(perms[0].name), "default");
	for (i = 0; i < 5; i++) perms[0].geometry_indices[i] = 0;

	for (p = 0; p < part_count; p++)
	{
		uint32_t comp_sz = (uint32_t)parts[p].vertex_count * 32u;
		uint32_t idx_sz = (uint32_t)parts[p].index_count * 2u;
		void *hw_verts = openforge_rt_phys_alloc(comp_sz);
		void *hw_tris = openforge_rt_phys_alloc(idx_sz);
		uint8_t *pt = gparts + (size_t)p * 0x68u;
		if (hw_verts && hw_tris)
		{
			rasterizer_geometry_compress_vertices(
				_rasterizer_vertex_type_model_uncompressed,
				parts[p].vertex_count, hw_verts, (long)comp_sz,
				parts[p].verts, (long)((uint32_t)parts[p].vertex_count * 68u));
			memcpy(hw_tris, parts[p].indices, idx_sz);
			dn_w16(pt + 0x04u, (uint16_t)parts[p].shader_index);
			pt[0x06u] = (uint8_t)(p > 0 ? p - 1 : 0xFF);
			pt[0x07u] = (uint8_t)(p + 1 < part_count ? p + 1 : 0xFF);
			dn_w16(pt + 0x08u, (uint16_t)parts[p].node_index);
			dn_w16(pt + 0x0Au, 0u);
			dn_wf32(pt + 0x0Cu, 1.0f);
			rasterizer_triangle_buffer_new(
				(struct triangle_buffer *)(pt + 0x44u),
				_triangle_buffer_type_precompiled_strip,
				parts[p].index_count - 2, hw_tris);
			rasterizer_vertex_buffer_new(
				(struct vertex_buffer *)(pt + 0x54u),
				_rasterizer_vertex_type_model_compressed,
				parts[p].vertex_count, hw_verts, (long)comp_sz);
		}
		dn_free_part(&parts[p]);
	}
	geoms[0].parts.count = part_count;
	geoms[0].parts.address = gparts;

	for (i = 0; i < shdr_count; i++)
	{
		dn_w32(mshdrs + (size_t)i * 0x20u + 0x00u, shdr_grps[i]);
		dn_w32(mshdrs + (size_t)i * 0x20u + 0x0Cu, (uint32_t)shdr_ids[i]);
	}

	mdl->node_list_checksum = 0x0F0F2442u;
	mdl->base_map_scale.i = max_u;
	mdl->base_map_scale.j = max_v;
	mdl->markers.count = 1;
	mdl->markers.address = markers;
	mdl->nodes.count = 4;
	mdl->nodes.address = nodes;
	mdl->regions.count = 1;
	mdl->regions.address = regions;
	mdl->geometries.count = 1;
	mdl->geometries.address = geoms;
	mdl->shaders.count = shdr_count;
	mdl->shaders.address = mshdrs;
	snprintf(name, sizeof(name), "%s_%u", DN_DUAL_SKY_MOD_PATH, s_live.dual_build_gen);
	s_live.h_dual_sky_mod = forge_append_runtime_tag_instance('mode', NONE, NONE, name, mdl);

	/* 4-node 'antr' */
	ag = (struct animation_graph *)openforge_rt_session_calloc(sizeof(struct animation_graph));
	agnodes = (uint8_t *)openforge_rt_session_calloc(4u * 0x40u);
	anim = (struct animation *)openforge_rt_session_calloc(sizeof(struct animation));
	s_live.dual_anim_frame_mem = (uint8_t *)openforge_rt_session_calloc((size_t)OF_DN_ANIM_FRAMES * OF_DN_DUAL_ANIM_FRAME_SIZE_SPIN);
	if (!ag || !agnodes || !anim || !s_live.dual_anim_frame_mem)
		return;
	for (i = 0; i < 4; i++)
	{
		uint8_t *an = agnodes + (size_t)i * 0x40u;
		snprintf((char *)an, 32, "%s", nodes[i].name);
		dn_w16(an + 0x20u, (uint16_t)nodes[i].next_sibling_node_index);
		dn_w16(an + 0x22u, (uint16_t)nodes[i].first_child_node_index);
		dn_w16(an + 0x24u, (uint16_t)nodes[i].parent_node_index);
	}
	snprintf(anim->name, sizeof(anim->name), "dual_orbit");
	anim->type = _animation_overlay;
	anim->frame_count = OF_DN_ANIM_FRAMES;
	anim->node_list_checksum = 0x0F0F2442u;
	anim->node_count = 4;
	anim->next_animation_index = NONE;
	anim->sound_index = NONE;
	anim->runtime_parent_animation_index = NONE;
	anim->data.address = s_live.dual_anim_frame_mem;

	s_live.dual_nodes_mem = nodes;
	s_live.dual_antr_anim = anim;
	dn_update_dual_rotations_in_place(dn);

	ag->nodes.count = 4;
	ag->nodes.address = agnodes;
	ag->animations.count = 1;
	ag->animations.address = anim;
	snprintf(name, sizeof(name), "%s_%u", DN_DUAL_SKY_ANTR_PATH, s_live.dual_build_gen);
	s_live.h_dual_sky_antr = forge_append_runtime_tag_instance('antr', NONE, NONE, name, ag);

	/* 'sky ' tag */
	sky_mem = (uint8_t *)openforge_rt_session_calloc(0xD0u);
	sky_anims = (uint8_t *)openforge_rt_session_calloc(0x24u);
	sky_lights = (uint8_t *)openforge_rt_session_calloc(0x74u);
	if (!sky_mem || !sky_anims || !sky_lights)
		return;
	s_live.dual_sky_tag_mem = sky_mem;
	dn_w32(sky_mem + 0x00u, 'mode');
	dn_w32(sky_mem + 0x0Cu, (uint32_t)s_live.h_dual_sky_mod);
	dn_w32(sky_mem + 0x10u, 'antr');
	dn_w32(sky_mem + 0x1Cu, (uint32_t)s_live.h_dual_sky_antr);
	dn_wf32(sky_mem + 0x58u, 0.14f);
	dn_wf32(sky_mem + 0x5Cu, 0.18f);
	dn_wf32(sky_mem + 0x60u, 0.28f);
	dn_wf32(sky_mem + 0x6Cu, 0.35f);
	dn_wf32(sky_mem + 0x70u, 25.0f);
	dn_wf32(sky_mem + 0x74u, 260.0f);
	dn_w32(sky_mem + 0xA4u, 0xFFFFFFFFu);

	dn_w16(sky_anims + 0x00u, 0u);
	dn_wf32(sky_anims + 0x04u, dn->cycle_period_sec);
	dn_w32(sky_mem + 0xB8u, 1u);
	*(void **)(sky_mem + 0xBCu) = sky_anims;

	dn_w32(sky_lights + 0x00u, orig_flare_idx != NONE ? 'lens' : 0u);
	dn_w32(sky_lights + 0x0Cu, (uint32_t)orig_flare_idx);
	snprintf((char *)(sky_lights + 0x10u), 32, "sun_flare");
	dn_w32(sky_lights + 0x4Cu, (dn->lighting_style == OF_DN_LIGHT_DARK_SUN_MOON) ? 0u : 1u);
	dn_wf32(sky_lights + 0x50u, 1.0f);
	dn_wf32(sky_lights + 0x54u, 0.94f);
	dn_wf32(sky_lights + 0x58u, 0.84f);
	dn_wf32(sky_lights + 0x5Cu, (dn->lighting_style == OF_DN_LIGHT_DARK_SUN_MOON) ? 0.0f : 1.0f);
	dn_w32(sky_mem + 0xC4u, 1u);
	*(void **)(sky_mem + 0xC8u) = sky_lights;

	snprintf(name, sizeof(name), "%s_%u", DN_DUAL_SKY_TAG_PATH, s_live.dual_build_gen);
	s_live.h_dual_sky_tag = forge_append_runtime_tag_instance('sky ', NONE, NONE, name, sky_mem);
	s_live.dual_day_sky_idx = day_sky_idx;
	snprintf(s_live.dual_night_sky_path, sizeof(s_live.dual_night_sky_path), "%s", dn->night_sky_tag_path);
	s_live.dual_extras = dn->sky_extras;
	s_live.dual_palette = dn->palette;
	s_live.dual_period = dn->cycle_period_sec;
	s_live.dual_start_h = dn->start_time_hours;
	s_live.dual_az = dn->orbit_azimuth_deg;
	s_live.dual_tilt = dn->orbit_tilt_deg;
	s_live.dual_day_yaw = dn->day_sky_yaw_deg;
	s_live.dual_day_pitch = dn->day_sky_pitch_deg;
	s_live.dual_day_roll = dn->day_sky_roll_deg;
	s_live.dual_night_yaw = dn->night_sky_yaw_deg;
	s_live.dual_night_pitch = dn->night_sky_pitch_deg;
	s_live.dual_night_roll = dn->night_sky_roll_deg;
	s_live.dual_night_spin = dn->night_sky_spin;
	s_live.dual_built = 1;
}

static int dn_point_has_valid_cluster(real_point3d const *pt)
{
	struct location loc;
	memset(&loc, 0, sizeof(loc));
	loc.leaf_index = NONE;
	loc.cluster_index = NONE;
	scenario_location_from_point(&loc, pt);
	return (loc.cluster_index != NONE) ? 1 : 0;
}

static void dn_invalidate_object_lighting_cache(void)
{
	struct object_iterator it;
	struct object_datum *obj;
	object_iterator_new(&it,
		_object_mask_scenery | _object_mask_machine | _object_mask_control |
		_object_mask_light_fixture | _object_mask_vehicle | _object_mask_weapon |
		_object_mask_equipment,
		0);
	while ((obj = (struct object_datum *)object_iterator_next(&it)) != NULL)
		obj->object.cached_render_state_index = NONE;
}

static int dn_find_valid_bsp_point(struct structure_bsp const *sbsp, real_point3d *out_pt)
{
	float cx, cy, z0, z1, dz;
	float min_valid_z = 0.0f, max_valid_z = 0.0f;
	int found_valid = 0;
	int i, gx, gy;
	real_point3d cand;

	if (!sbsp || !out_pt)
		return 0;
	cx = 0.5f * (sbsp->world_bounds.x0 + sbsp->world_bounds.x1);
	cy = 0.5f * (sbsp->world_bounds.y0 + sbsp->world_bounds.y1);
	z0 = sbsp->world_bounds.z0;
	z1 = sbsp->world_bounds.z1;
	dz = z1 - z0;
	if (dz < 2.0f) dz = 2.0f;

	/* Scan center column to find full valid vertical span, then anchor at mid-sky
	   so horizontal dawn/dusk rays sweep widely instead of hitting domed ceilings. */
	for (i = 0; i < 16; i++)
	{
		float t = (float)i / 15.0f;
		cand.x = cx;
		cand.y = cy;
		cand.z = (z1 - 2.0f) - t * (dz - 3.5f);
		if (dn_point_has_valid_cluster(&cand))
		{
			if (!found_valid)
			{
				min_valid_z = cand.z;
				max_valid_z = cand.z;
				found_valid = 1;
			}
			else
			{
				if (cand.z < min_valid_z) min_valid_z = cand.z;
				if (cand.z > max_valid_z) max_valid_z = cand.z;
			}
		}
	}
	if (found_valid)
	{
		cand.x = cx;
		cand.y = cy;
		cand.z = min_valid_z + (max_valid_z - min_valid_z) * 0.45f;
		if (dn_point_has_valid_cluster(&cand))
		{
			*out_pt = cand;
			return 1;
		}
		cand.z = max_valid_z;
		*out_pt = cand;
		return 1;
	}
	/* Fallback 3x3 XY grid at mid height */
	{
		float sx = (sbsp->world_bounds.x1 - sbsp->world_bounds.x0) * 0.22f;
		float sy = (sbsp->world_bounds.y1 - sbsp->world_bounds.y0) * 0.22f;
		for (gy = -1; gy <= 1; gy++)
		{
			for (gx = -1; gx <= 1; gx++)
			{
				cand.x = cx + (float)gx * sx;
				cand.y = cy + (float)gy * sy;
				cand.z = z0 + dz * 0.50f;
				if (dn_point_has_valid_cluster(&cand))
				{
					*out_pt = cand;
					return 1;
				}
			}
		}
	}
	/* Last resort: Monitor camera position (always inside valid BSP) */
	cand.x = g_forge.cam_x;
	cand.y = g_forge.cam_y;
	cand.z = g_forge.cam_z;
	*out_pt = cand;
	return dn_point_has_valid_cluster(&cand);
}

static void dn_clamp_point_in_bsp(real_point3d const *base, float const dir[3], float max_dist, real_point3d *out_pt)
{
	real_point3d test;
	float lo = 0.0f, hi = 1.0f, t;
	int step;

	test.x = base->x + dir[0] * max_dist;
	test.y = base->y + dir[1] * max_dist;
	test.z = base->z + dir[2] * max_dist;
	if (dn_point_has_valid_cluster(&test))
	{
		*out_pt = test;
		return;
	}

	for (step = 0; step < 10; step++)
	{
		t = 0.5f * (lo + hi);
		test.x = base->x + dir[0] * (max_dist * t);
		test.y = base->y + dir[1] * (max_dist * t);
		test.z = base->z + dir[2] * (max_dist * t);
		if (dn_point_has_valid_cluster(&test))
			lo = t;
		else
			hi = t;
	}

	t = lo * 0.88f;
	out_pt->x = base->x + dir[0] * (max_dist * t);
	out_pt->y = base->y + dir[1] * (max_dist * t);
	out_pt->z = base->z + dir[2] * (max_dist * t);
	if (!dn_point_has_valid_cluster(out_pt))
		*out_pt = *base;
}

extern int openforge_env_get_outdoor_fog_override(float out_rgb[3], float *out_density, float *out_start, float *out_opaque);

static void dn_update_preview_fog(struct openforge_day_night_state const *dn)
{
	uint8_t *sky_mem;
	float fog_rgb[3], fog_d = 0.35f, fog_s = 25.0f, fog_o = 260.0f;

	if (!dn || !dn->enabled)
		return;
	if (openforge_env_get_outdoor_fog_override(NULL, NULL, NULL, NULL))
		return;
	sky_mem = (dn->mode == OF_DN_MODE_MOVING_SUN_KEEP_SKY)
		? (uint8_t *)s_live.keep_sky_tag_mem
		: ((dn->mode == OF_DN_MODE_DUAL_SKY_BLEND)
			? (uint8_t *)s_live.dual_sky_tag_mem
			: (uint8_t *)s_live.sky_tag_mem);
	if (!sky_mem)
		return;
	openforge_dn_sample_fog(dn->palette, dn->preview_time_hours, fog_rgb, &fog_d, &fog_s, &fog_o);
	dn_wf32(sky_mem + 0x58u, fog_rgb[0]);
	dn_wf32(sky_mem + 0x5Cu, fog_rgb[1]);
	dn_wf32(sky_mem + 0x60u, fog_rgb[2]);
	dn_wf32(sky_mem + 0x6Cu, fog_d);
	dn_wf32(sky_mem + 0x70u, fog_s);
	dn_wf32(sky_mem + 0x74u, fog_o);
}

static void dn_update_preview_light(struct openforge_day_night_state const *dn)
{
	struct structure_bsp *sbsp = global_structure_bsp_get();
	float sun_dir[3], neg_sun[3], rgb[3];
	float span = 80.0f, light_r, arm_r, style_mult;
	real_point3d base, pos;
	real_vector3d fwd;
	float sun_t, moon_t, sun_scale, moon_scale;

	{
		int dark_mode = (dn->lighting_style == OF_DN_LIGHT_DARK_SUN_MOON) ? 1 : 0;
		void *sky_mems[3];
		int smi;
		sky_mems[0] = s_live.sky_tag_mem;
		sky_mems[1] = s_live.dual_sky_tag_mem;
		sky_mems[2] = s_live.keep_sky_tag_mem;
		for (smi = 0; smi < 3; smi++)
		{
			if (sky_mems[smi])
			{
				struct tag_block *slb = (struct tag_block *)((uint8_t *)sky_mems[smi] + 0xC4u);
				int sli;
				for (sli = 0; slb->address && sli < slb->count; sli++)
				{
					uint8_t *sl = (uint8_t *)slb->address + (size_t)sli * 0x74u;
					dn_w32(sl + 0x4Cu, dark_mode ? 0u : 1u);
					dn_wf32(sl + 0x5Cu, dark_mode ? 0.0f : 1.0f);
				}
			}
		}
	}

	dn_update_preview_fog(dn);

	if (!dn || !dn->enabled || !dn->dynamic_sun_light || dn->lighting_style == OF_DN_LIGHT_SKY_ONLY ||
		!s_live.built || s_live.h_preview_light_def == NONE)
	{
		if (s_live.h_preview_light_obj != NONE)
		{
			light_delete(s_live.h_preview_light_obj);
			s_live.h_preview_light_obj = NONE;
		}
		if (s_live.h_preview_boost_light_obj != NONE)
		{
			light_delete(s_live.h_preview_boost_light_obj);
			s_live.h_preview_boost_light_obj = NONE;
		}
		if (s_live.h_preview_moon_light_obj != NONE)
		{
			light_delete(s_live.h_preview_moon_light_obj);
			s_live.h_preview_moon_light_obj = NONE;
		}
		if (s_live.has_saved_default_lighting)
		{
			if (sbsp)
				sbsp->default_lighting = s_live.saved_default_lighting;
			s_live.has_saved_default_lighting = 0;
			s_live.has_last_light_scale = 0;
			dn_invalidate_object_lighting_cache();
		}
		return;
	}
	if (!sbsp)
		return;

	span = (sbsp->world_bounds.x1 - sbsp->world_bounds.x0);
	if (sbsp->world_bounds.y1 - sbsp->world_bounds.y0 > span)
		span = sbsp->world_bounds.y1 - sbsp->world_bounds.y0;
	if (span < 40.0f) span = 40.0f;
	if (span > 260.0f) span = 260.0f;
	dn_find_valid_bsp_point(sbsp, &base);
	{
		float clear_up = sbsp->world_bounds.z1 - base.z;
		float vert_arm = dn_clampf(clear_up * 0.80f, 10.0f, 45.0f);
		float horiz_arm = dn_clampf(span * 0.36f, 14.0f, 48.0f);
		arm_r = (vert_arm < horiz_arm) ? vert_arm : horiz_arm;
	}
	light_r = dn_clampf(span * 3.8f, 380.0f, 920.0f);
	style_mult = (dn->lighting_style == OF_DN_LIGHT_TWILIGHT_BALANCED) ? 0.55f : 1.0f;

	openforge_dn_sun_direction(dn, dn->preview_time_hours, sun_dir);
	neg_sun[0] = -sun_dir[0];
	neg_sun[1] = -sun_dir[1];
	neg_sun[2] = -sun_dir[2];
	openforge_dn_sample_sun_color(dn->palette, dn->preview_time_hours, rgb);

	/* Smooth fade to exact 0.0 below horizon to prevent underground bleed */
	sun_t = dn_clampf((sun_dir[2] + 0.04f) / 0.24f, 0.0f, 1.0f);
	sun_t = sun_t * sun_t * (3.0f - 2.0f * sun_t);
	sun_scale = dn_clampf(dn->dynamic_light_intensity * style_mult * sun_t, 0.0f, 1.0f);

	moon_t = dn_clampf((-sun_dir[2] + 0.04f) / 0.24f, 0.0f, 1.0f);
	moon_t = moon_t * moon_t * (3.0f - 2.0f * moon_t);
	moon_scale = dn_clampf(dn->dynamic_light_intensity * style_mult * 0.45f * moon_t, 0.0f, 1.0f);

	/* Keep sbsp->default_lighting synced to current Sun/Moon phase so scenery objects darken at night */
	{
		struct dn_palette_def const *pd = &s_palettes[(dn->palette >= 0 && dn->palette < OF_DN_PALETTE_COUNT) ? dn->palette : 0];
		float amb_r = 0.06f + rgb[0] * sun_scale * 0.32f + pd->moon_rgb[0] * moon_scale * 0.18f;
		float amb_g = 0.08f + rgb[1] * sun_scale * 0.32f + pd->moon_rgb[1] * moon_scale * 0.18f;
		float amb_b = 0.14f + rgb[2] * sun_scale * 0.32f + pd->moon_rgb[2] * moon_scale * 0.22f;
		if (!s_live.has_saved_default_lighting)
		{
			s_live.saved_default_lighting = sbsp->default_lighting;
			s_live.has_saved_default_lighting = 1;
		}
		sbsp->default_lighting.ambient_color.red = dn_clampf(amb_r, 0.04f, 0.90f);
		sbsp->default_lighting.ambient_color.green = dn_clampf(amb_g, 0.05f, 0.90f);
		sbsp->default_lighting.ambient_color.blue = dn_clampf(amb_b, 0.09f, 0.95f);
		if (sbsp->default_lighting.distant_light_count > 0)
		{
			int dl_i;
			if (sun_scale >= moon_scale)
			{
				sbsp->default_lighting.distant_lights[0].color.red = rgb[0] * sun_scale;
				sbsp->default_lighting.distant_lights[0].color.green = rgb[1] * sun_scale;
				sbsp->default_lighting.distant_lights[0].color.blue = rgb[2] * sun_scale;
				sbsp->default_lighting.distant_lights[0].direction.i = -sun_dir[0];
				sbsp->default_lighting.distant_lights[0].direction.j = -sun_dir[1];
				sbsp->default_lighting.distant_lights[0].direction.k = -sun_dir[2];
				sbsp->default_lighting.shadow_vector.i = -sun_dir[0];
				sbsp->default_lighting.shadow_vector.j = -sun_dir[1];
				sbsp->default_lighting.shadow_vector.k = -sun_dir[2];
				sbsp->default_lighting.shadow_color.red = rgb[0] * sun_scale * 0.45f;
				sbsp->default_lighting.shadow_color.green = rgb[1] * sun_scale * 0.45f;
				sbsp->default_lighting.shadow_color.blue = rgb[2] * sun_scale * 0.45f;
			}
			else
			{
				sbsp->default_lighting.distant_lights[0].color.red = pd->moon_rgb[0] * moon_scale;
				sbsp->default_lighting.distant_lights[0].color.green = pd->moon_rgb[1] * moon_scale;
				sbsp->default_lighting.distant_lights[0].color.blue = pd->moon_rgb[2] * moon_scale;
				sbsp->default_lighting.distant_lights[0].direction.i = sun_dir[0];
				sbsp->default_lighting.distant_lights[0].direction.j = sun_dir[1];
				sbsp->default_lighting.distant_lights[0].direction.k = sun_dir[2];
				sbsp->default_lighting.shadow_vector.i = sun_dir[0];
				sbsp->default_lighting.shadow_vector.j = sun_dir[1];
				sbsp->default_lighting.shadow_vector.k = sun_dir[2];
				sbsp->default_lighting.shadow_color.red = pd->moon_rgb[0] * moon_scale * 0.35f;
				sbsp->default_lighting.shadow_color.green = pd->moon_rgb[1] * moon_scale * 0.35f;
				sbsp->default_lighting.shadow_color.blue = pd->moon_rgb[2] * moon_scale * 0.35f;
			}
			for (dl_i = 1; dl_i < sbsp->default_lighting.distant_light_count && dl_i < 2; dl_i++)
			{
				sbsp->default_lighting.distant_lights[dl_i].color.red = 0.0f;
				sbsp->default_lighting.distant_lights[dl_i].color.green = 0.0f;
				sbsp->default_lighting.distant_lights[dl_i].color.blue = 0.0f;
			}
		}
		if (!s_live.has_last_light_scale ||
			(float)fabs((double)(sun_scale - s_live.last_light_sun_scale)) > 0.04f ||
			(float)fabs((double)(moon_scale - s_live.last_light_moon_scale)) > 0.04f)
		{
			dn_invalidate_object_lighting_cache();
			s_live.last_light_sun_scale = sun_scale;
			s_live.last_light_moon_scale = moon_scale;
			s_live.has_last_light_scale = 1;
		}
	}

	if (s_live.h_preview_light_obj != NONE)
	{
		light_delete(s_live.h_preview_light_obj);
		s_live.h_preview_light_obj = NONE;
	}
	if (s_live.h_preview_boost_light_obj != NONE)
	{
		light_delete(s_live.h_preview_boost_light_obj);
		s_live.h_preview_boost_light_obj = NONE;
	}
	if (s_live.preview_light_mem && sun_scale > 0.01f)
	{
		uint8_t *ld = (uint8_t *)s_live.preview_light_mem;
		dn_wf32(ld + 0x04u, light_r);
		dn_wf32(ld + 0x3Cu, rgb[0] * sun_scale);
		dn_wf32(ld + 0x40u, rgb[1] * sun_scale);
		dn_wf32(ld + 0x44u, rgb[2] * sun_scale);
		dn_wf32(ld + 0x4Cu, rgb[0] * sun_scale);
		dn_wf32(ld + 0x50u, rgb[1] * sun_scale);
		dn_wf32(ld + 0x54u, rgb[2] * sun_scale);
		dn_clamp_point_in_bsp(&base, sun_dir, arm_r, &pos);
		fwd.i = -sun_dir[0];
		fwd.j = -sun_dir[1];
		fwd.k = -(sun_dir[2] > 0.05f ? sun_dir[2] : 0.05f);
		normalize3d(&fwd);
		s_live.h_preview_light_obj = light_new_unattached(
			s_live.h_preview_light_def, NONE, NONE, &pos, &fwd, 1.0f);
		if (s_live.preview_boost_light_mem && s_live.h_preview_boost_light_def != NONE &&
			dn->lighting_style == OF_DN_LIGHT_DARK_SUN_MOON)
		{
			uint8_t *bld = (uint8_t *)s_live.preview_boost_light_mem;
			float br = dn_clampf(rgb[0] * 0.88f * sun_scale, 0.0f, 1.0f);
			float bg = dn_clampf(rgb[1] * 0.84f * sun_scale, 0.0f, 1.0f);
			float bb = dn_clampf(rgb[2] * 0.80f * sun_scale, 0.0f, 1.0f);
			dn_wf32(bld + 0x04u, light_r);
			dn_wf32(bld + 0x3Cu, br);
			dn_wf32(bld + 0x40u, bg);
			dn_wf32(bld + 0x44u, bb);
			dn_wf32(bld + 0x4Cu, br);
			dn_wf32(bld + 0x50u, bg);
			dn_wf32(bld + 0x54u, bb);
			s_live.h_preview_boost_light_obj = light_new_unattached(
				s_live.h_preview_boost_light_def, NONE, NONE, &pos, &fwd, 1.0f);
		}
	}

	if (s_live.h_preview_moon_light_obj != NONE)
	{
		light_delete(s_live.h_preview_moon_light_obj);
		s_live.h_preview_moon_light_obj = NONE;
	}
	if (s_live.preview_moon_light_mem && s_live.h_preview_moon_light_def != NONE && moon_scale > 0.01f)
	{
		struct dn_palette_def const *pd = &s_palettes[(dn->palette >= 0 && dn->palette < OF_DN_PALETTE_COUNT) ? dn->palette : 0];
		uint8_t *mld = (uint8_t *)s_live.preview_moon_light_mem;
		dn_wf32(mld + 0x04u, light_r);
		dn_wf32(mld + 0x3Cu, pd->moon_rgb[0] * moon_scale);
		dn_wf32(mld + 0x40u, pd->moon_rgb[1] * moon_scale);
		dn_wf32(mld + 0x44u, pd->moon_rgb[2] * moon_scale);
		dn_wf32(mld + 0x4Cu, pd->moon_rgb[0] * moon_scale);
		dn_wf32(mld + 0x50u, pd->moon_rgb[1] * moon_scale);
		dn_wf32(mld + 0x54u, pd->moon_rgb[2] * moon_scale);
		dn_clamp_point_in_bsp(&base, neg_sun, arm_r, &pos);
		fwd.i = sun_dir[0];
		fwd.j = sun_dir[1];
		fwd.k = -((-sun_dir[2]) > 0.05f ? (-sun_dir[2]) : 0.05f);
		normalize3d(&fwd);
		s_live.h_preview_moon_light_obj = light_new_unattached(
			s_live.h_preview_moon_light_def, NONE, NONE, &pos, &fwd, 1.0f);
	}
}

void openforge_dn_apply_live(struct openforge_day_night_state const *dn, long orig_sky_idx)
{
	struct scenario *scnr = global_scenario_try_and_get();
	if (!dn || !scnr)
		return;

	if (!dn->enabled)
	{
		openforge_dn_restore_live(orig_sky_idx);
		return;
	}

	if (!s_live.has_saved_sky && scnr->sky_references.count > 0)
	{
		int si, scnt = (scnr->sky_references.count > 16) ? 16 : (int)scnr->sky_references.count;
		s_live.saved_orig_sky = TAG_BLOCK_GET_ELEMENT(&scnr->sky_references, 0, struct tag_reference)->index;
		s_live.saved_orig_sky_count = scnt;
		for (si = 0; si < scnt; si++)
			s_live.saved_orig_skies[si] = TAG_BLOCK_GET_ELEMENT(&scnr->sky_references, si, struct tag_reference)->index;
		s_live.has_saved_sky = 1;
	}

	dn_build_live_runtime_assets(dn, s_live.has_saved_sky ? s_live.saved_orig_sky : orig_sky_idx);
	if (!s_live.built)
		return;
	if (dn->mode == OF_DN_MODE_MOVING_SUN_KEEP_SKY && !s_live.keep_built)
		dn_build_live_keep_sky_assets(dn, s_live.has_saved_sky ? s_live.saved_orig_sky : orig_sky_idx);
	if (dn->mode == OF_DN_MODE_DUAL_SKY_BLEND)
	{
		long day_idx = (orig_sky_idx != NONE) ? orig_sky_idx : (s_live.has_saved_sky ? s_live.saved_orig_sky : NONE);
		int need_rebuild = (!s_live.dual_built ||
			s_live.dual_day_sky_idx != day_idx ||
			_stricmp(s_live.dual_night_sky_path, dn->night_sky_tag_path) != 0 ||
			s_live.dual_extras != dn->sky_extras);
		if (need_rebuild)
			dn_build_live_dual_sky_assets(dn, day_idx);
		else
		{
			if (dn->day_sky_yaw_deg != s_live.dual_day_yaw ||
				dn->day_sky_pitch_deg != s_live.dual_day_pitch ||
				dn->day_sky_roll_deg != s_live.dual_day_roll ||
				dn->night_sky_yaw_deg != s_live.dual_night_yaw ||
				dn->night_sky_pitch_deg != s_live.dual_night_pitch ||
				dn->night_sky_roll_deg != s_live.dual_night_roll ||
				dn->night_sky_spin != s_live.dual_night_spin ||
				dn->orbit_azimuth_deg != s_live.dual_az ||
				dn->orbit_tilt_deg != s_live.dual_tilt ||
				dn->start_time_hours != s_live.dual_start_h)
			{
				dn_update_dual_rotations_in_place(dn);
				s_live.dual_day_yaw = dn->day_sky_yaw_deg;
				s_live.dual_day_pitch = dn->day_sky_pitch_deg;
				s_live.dual_day_roll = dn->day_sky_roll_deg;
				s_live.dual_night_yaw = dn->night_sky_yaw_deg;
				s_live.dual_night_pitch = dn->night_sky_pitch_deg;
				s_live.dual_night_roll = dn->night_sky_roll_deg;
				s_live.dual_night_spin = dn->night_sky_spin;
				s_live.dual_az = dn->orbit_azimuth_deg;
				s_live.dual_tilt = dn->orbit_tilt_deg;
			}
			if (s_live.dual_built && (dn->cycle_period_sec != s_live.dual_period || dn->start_time_hours != s_live.dual_start_h))
			{
				float sp = (dn->start_time_hours / 24.0f) * dn->cycle_period_sec;
				float slide_p = dn->cycle_period_sec * DN_SLIDE_PERIOD_SCALE;
				int mi;
				for (mi = 0; mi < s_live.dual_anim_map_count; mi++)
				{
					if (s_live.dual_anim_maps[mi])
					{
						dn_wf32(s_live.dual_anim_maps[mi] + 0x04u, slide_p);
						dn_wf32(s_live.dual_anim_maps[mi] + 0x08u, sp);
					}
				}
				if (s_live.dual_sky_tag_mem)
				{
					uint8_t *dsa = *(uint8_t **)((uint8_t *)s_live.dual_sky_tag_mem + 0xBCu);
					if (dsa) dn_wf32(dsa + 0x04u, dn->cycle_period_sec);
				}
				s_live.dual_period = dn->cycle_period_sec;
				s_live.dual_start_h = dn->start_time_hours;
			}
		}
	}

	/* Refresh palette LUT textures in place when palette changes */
	if (dn->palette != s_live.last_palette)
	{
		uint32_t *pix_lut = (uint32_t *)malloc((size_t)(OF_DN_LUT_W * OF_DN_LUT_H) * 4u);
		uint32_t *pix_mask = (uint32_t *)malloc((size_t)(OF_DN_MASK_W * OF_DN_MASK_H) * 4u);
		uint32_t *pix_moon = (uint32_t *)malloc((size_t)(OF_DN_DISC_SZ * OF_DN_DISC_SZ) * 4u);
		if (pix_lut && s_live.b_lut)
		{
			openforge_dn_build_sky_lut_pixels(dn->palette, pix_lut);
			openforge_rt_update_bitmap_pixels(s_live.b_lut, pix_lut, OF_DN_LUT_W, OF_DN_LUT_H);
		}
		if (pix_mask && s_live.b_mask)
		{
			openforge_dn_build_tod_mask_pixels(dn->palette, pix_mask);
			openforge_rt_update_bitmap_pixels(s_live.b_mask, pix_mask, OF_DN_MASK_W, OF_DN_MASK_H);
		}
		if (pix_moon && s_live.b_moon)
		{
			openforge_dn_build_moon_pixels(dn->palette, pix_moon);
			openforge_rt_update_bitmap_pixels(s_live.b_moon, pix_moon, OF_DN_DISC_SZ, OF_DN_DISC_SZ);
		}
		free(pix_lut); free(pix_mask); free(pix_moon);
		s_live.last_palette = dn->palette;
	}

	/* Refresh sky extra parts when toggle changes */
	if (dn->sky_extras != s_live.last_extras)
	{
		dn_sync_live_sky_parts(dn->sky_extras);
		s_live.last_extras = dn->sky_extras;
	}

	/* Refresh orbit animation frames when tilt/azimuth/start time changes */
	if (dn->start_time_hours != s_live.last_start_h ||
		dn->orbit_azimuth_deg != s_live.last_az ||
		dn->orbit_tilt_deg != s_live.last_tilt)
	{
		if (s_live.anim_frame_mem)
			openforge_dn_build_orbit_antr_frames(dn, OF_DN_ANIM_FRAMES, s_live.anim_frame_mem);
		if (s_live.keep_anim_frame_mem)
			dn_build_rig_antr_frames(dn, OF_DN_ANIM_FRAMES, s_live.keep_anim_frame_mem);
		s_live.last_az = dn->orbit_azimuth_deg;
		s_live.last_tilt = dn->orbit_tilt_deg;
	}

	/* Update period & start phase on all animated shaders and sky animations */
	if (dn->cycle_period_sec != s_live.last_period || dn->start_time_hours != s_live.last_start_h)
	{
		float start_phase_sec = (dn->start_time_hours / 24.0f) * dn->cycle_period_sec;
		float slide_period = dn->cycle_period_sec * DN_SLIDE_PERIOD_SCALE;
		if (s_live.maps_sky_mem)
		{
			uint8_t *m0 = s_live.maps_sky_mem + 0xA4u;
			dn_wf32(m0 + 0x04u, slide_period);
			dn_wf32(m0 + 0x08u, start_phase_sec);
		}
		if (s_live.maps_stars_mem)
		{
			uint8_t *m1 = s_live.maps_stars_mem + 0xDCu + 0xA4u;
			dn_wf32(m1 + 0x04u, slide_period);
			dn_wf32(m1 + 0x08u, start_phase_sec);
		}
		if (s_live.maps_clouds_mem)
		{
			uint8_t *m1 = s_live.maps_clouds_mem + 0xDCu + 0xA4u;
			dn_wf32(m1 + 0x04u, slide_period);
			dn_wf32(m1 + 0x08u, start_phase_sec);
		}
		if (s_live.sky_tag_mem)
		{
			uint8_t *sa = *(uint8_t **)((uint8_t *)s_live.sky_tag_mem + 0xBCu);
			if (sa) dn_wf32(sa + 0x04u, dn->cycle_period_sec);
		}
		if (s_live.keep_sky_tag_mem)
		{
			struct tag_block *ksa = (struct tag_block *)((uint8_t *)s_live.keep_sky_tag_mem + 0xB8u);
			if (ksa->count > 0 && ksa->address)
				dn_wf32((uint8_t *)ksa->address + (size_t)(ksa->count - 1) * 0x24u + 0x04u, dn->cycle_period_sec);
		}
		s_live.last_period = dn->cycle_period_sec;
		s_live.last_start_h = dn->start_time_hours;
	}

	if (scnr->sky_references.count > 0)
	{
		int si;
		long target_sky = NONE;
		if (dn->mode == OF_DN_MODE_FULL_CYCLE && s_live.h_sky_tag != NONE)
			target_sky = s_live.h_sky_tag;
		else if (dn->mode == OF_DN_MODE_MOVING_SUN_KEEP_SKY && s_live.h_keep_sky_tag != NONE)
			target_sky = s_live.h_keep_sky_tag;
		else if (dn->mode == OF_DN_MODE_DUAL_SKY_BLEND && s_live.h_dual_sky_tag != NONE)
			target_sky = s_live.h_dual_sky_tag;
		for (si = 0; si < scnr->sky_references.count; si++)
		{
			struct tag_reference *sref = TAG_BLOCK_GET_ELEMENT(&scnr->sky_references, si, struct tag_reference);
			if (!sref) continue;
			if (target_sky != NONE)
				sref->index = target_sky;
			else if (s_live.has_saved_sky && si < s_live.saved_orig_sky_count && s_live.saved_orig_skies[si] != NONE)
				sref->index = s_live.saved_orig_skies[si];
			else if (s_live.has_saved_sky && s_live.saved_orig_sky != NONE)
				sref->index = s_live.saved_orig_sky;
		}
	}

	{
		int dark_mode = (dn->lighting_style == OF_DN_LIGHT_DARK_SUN_MOON) ? 1 : 0;
		void *sky_mems[3];
		int smi, sli;
		sky_mems[0] = s_live.dual_sky_tag_mem;
		sky_mems[1] = s_live.sky_tag_mem;
		sky_mems[2] = s_live.keep_sky_tag_mem;
		for (smi = 0; smi < 3; smi++)
		{
			if (sky_mems[smi])
			{
				struct tag_block *slb = (struct tag_block *)((uint8_t *)sky_mems[smi] + 0xC4u);
				for (sli = 0; slb->address && sli < slb->count; sli++)
				{
					uint8_t *sl = (uint8_t *)slb->address + (size_t)sli * 0x74u;
					dn_w32(sl + 0x4Cu, dark_mode ? 0u : 1u);
					dn_wf32(sl + 0x5Cu, dark_mode ? 0.0f : 1.0f);
				}
			}
		}
	}

	dn_update_preview_fog(dn);
	dn_update_preview_light(dn);
	s_live.active = 1;
}

void openforge_dn_tick_live(struct openforge_day_night_state *dn, float dt_sec, int in_monitor_mode)
{
	float mult, period, anim_phase, shader_time;
	short anim_slot;

	if (!dn || !dn->enabled || !in_monitor_mode)
	{
		openforge_render_sky_set_preview_phase(0, 0.0f, FALSE);
		openforge_shader_set_preview_time_override(FALSE, 0.0f);
		return;
	}

	if (!s_live.active)
		openforge_dn_apply_live(dn, s_live.has_saved_sky ? s_live.saved_orig_sky : NONE);

	period = dn_clampf(dn->cycle_period_sec, OF_DN_MIN_PERIOD_SEC, OF_DN_MAX_PERIOD_SEC);
	mult = s_dn_speed_mults[(dn->preview_speed_idx >= 0 && dn->preview_speed_idx <= 4) ? dn->preview_speed_idx : 2];
	if (mult > 0.0f && dt_sec > 0.0f && dt_sec < 0.5f)
		dn->preview_time_hours = dn_wrap_hour(dn->preview_time_hours + (dt_sec * mult / period) * 24.0f);

	anim_phase = dn_wrap_hour(dn->preview_time_hours - dn->start_time_hours) / 24.0f;
	shader_time = (dn_wrap_hour(dn->preview_time_hours - dn->start_time_hours) / 24.0f) * period;
	anim_slot = (dn->mode == OF_DN_MODE_MOVING_SUN_KEEP_SKY && s_live.keep_built) ? s_live.keep_sky_anim_slot : 0;

	openforge_render_sky_set_preview_phase(anim_slot, anim_phase, TRUE);
	openforge_shader_set_preview_time_override(TRUE, shader_time);

	/* Update orbiting dynamic preview light gently at ~15 Hz */
	{
		static float s_light_acc = 0.0f;
		s_light_acc += dt_sec;
		if (s_light_acc >= 0.065f)
		{
			s_light_acc = 0.0f;
			dn_update_preview_light(dn);
		}
	}
}

void openforge_dn_render_3d_gizmo(struct openforge_day_night_state const *dn, int show_gizmo)
{
	struct structure_bsp const *sbsp = global_structure_bsp_get();
	float cx, cy, cz, rad;
	int seg;
	float sun_dir[3], pt[3];

	if (!dn || !dn->enabled || !show_gizmo || !sbsp)
		return;

	cx = 0.5f * (sbsp->world_bounds.x0 + sbsp->world_bounds.x1);
	cy = 0.5f * (sbsp->world_bounds.y0 + sbsp->world_bounds.y1);
	cz = sbsp->world_bounds.z0 + 2.0f;
	rad = 0.35f * (sbsp->world_bounds.x1 - sbsp->world_bounds.x0);
	if (rad < 16.0f) rad = 16.0f;
	if (rad > 65.0f) rad = 65.0f;

	for (seg = 0; seg < 24; seg++)
	{
		float h0 = 6.0f + ((float)seg / 24.0f) * 12.0f;
		float h1 = 6.0f + ((float)(seg + 1) / 24.0f) * 12.0f;
		float d0[3], d1[3], p0[3], p1[3];
		openforge_dn_sun_direction(dn, h0, d0);
		openforge_dn_sun_direction(dn, h1, d1);
		p0[0] = cx + d0[0] * rad; p0[1] = cy + d0[1] * rad; p0[2] = cz + d0[2] * rad;
		p1[0] = cx + d1[0] * rad; p1[1] = cy + d1[1] * rad; p1[2] = cz + d1[2] * rad;
		openforge_draw_world_line(p0, p1, 2 /* blue/cyan */, 1.3f);
	}

	openforge_dn_sun_direction(dn, dn->preview_time_hours, sun_dir);
	if (sun_dir[2] > -0.1f)
	{
		pt[0] = cx + sun_dir[0] * rad;
		pt[1] = cy + sun_dir[1] * rad;
		pt[2] = cz + sun_dir[2] * rad;
		openforge_draw_world_diamond(pt, 1.3f, 0 /* gold sun */);
	}
	if (-sun_dir[2] > -0.1f && dn->sky_extras <= OF_DN_EXTRAS_NO_CLOUDS)
	{
		pt[0] = cx - sun_dir[0] * rad;
		pt[1] = cy - sun_dir[1] * rad;
		pt[2] = cz - sun_dir[2] * rad;
		openforge_draw_world_diamond(pt, 1.0f, 2 /* blue/cyan moon */);
	}
}

void openforge_dn_restore_live(long orig_sky_idx)
{
	struct scenario *scnr = global_scenario_try_and_get();
	long restore_idx = s_live.has_saved_sky ? s_live.saved_orig_sky : orig_sky_idx;

	openforge_render_sky_set_preview_phase(0, 0.0f, FALSE);
	openforge_shader_set_preview_time_override(FALSE, 0.0f);

	if (s_live.h_preview_light_obj != NONE)
	{
		light_delete(s_live.h_preview_light_obj);
		s_live.h_preview_light_obj = NONE;
	}
	if (s_live.h_preview_boost_light_obj != NONE)
	{
		light_delete(s_live.h_preview_boost_light_obj);
		s_live.h_preview_boost_light_obj = NONE;
	}
	if (s_live.h_preview_moon_light_obj != NONE)
	{
		light_delete(s_live.h_preview_moon_light_obj);
		s_live.h_preview_moon_light_obj = NONE;
	}
	if (s_live.has_saved_default_lighting)
	{
		struct structure_bsp *sbsp = global_structure_bsp_get();
		if (sbsp)
			sbsp->default_lighting = s_live.saved_default_lighting;
		s_live.has_saved_default_lighting = 0;
		s_live.has_last_light_scale = 0;
		dn_invalidate_object_lighting_cache();
	}
	if (scnr && scnr->sky_references.count > 0)
	{
		int si;
		for (si = 0; si < scnr->sky_references.count; si++)
		{
			struct tag_reference *sref = TAG_BLOCK_GET_ELEMENT(&scnr->sky_references, si, struct tag_reference);
			if (!sref) continue;
			if (s_live.has_saved_sky && si < s_live.saved_orig_sky_count && s_live.saved_orig_skies[si] != NONE)
				sref->index = s_live.saved_orig_skies[si];
			else if (restore_idx != NONE)
				sref->index = restore_idx;
		}
	}
	s_live.active = 0;
}

void openforge_dn_level_reset(void)
{
	openforge_render_sky_set_preview_phase(0, 0.0f, FALSE);
	openforge_shader_set_preview_time_override(FALSE, 0.0f);
	memset(&s_live, 0, sizeof(s_live));
	s_live.h_lut_bitm = NONE;
	s_live.h_mask_bitm = NONE;
	s_live.h_cloud_bitm = NONE;
	s_live.h_star_bitm = NONE;
	s_live.h_sun_bitm = NONE;
	s_live.h_moon_bitm = NONE;
	s_live.h_shdr_sky = NONE;
	s_live.h_shdr_stars = NONE;
	s_live.h_shdr_clouds = NONE;
	s_live.h_shdr_sun = NONE;
	s_live.h_shdr_moon = NONE;
	s_live.h_sky_mod = NONE;
	s_live.h_sky_antr = NONE;
	s_live.h_sky_tag = NONE;
	s_live.h_keep_sky_mod = NONE;
	s_live.h_keep_sky_antr = NONE;
	s_live.h_keep_sky_tag = NONE;
	s_live.h_dual_sky_mod = NONE;
	s_live.h_dual_sky_antr = NONE;
	s_live.h_dual_sky_tag = NONE;
	s_live.dual_day_sky_idx = NONE;
	s_live.h_preview_light_def = NONE;
	s_live.h_preview_light_obj = NONE;
	s_live.h_preview_boost_light_def = NONE;
	s_live.h_preview_boost_light_obj = NONE;
	s_live.h_preview_moon_light_def = NONE;
	s_live.h_preview_moon_light_obj = NONE;
	s_live.saved_orig_sky = NONE;
	s_live.saved_orig_sky_count = 0;
}

/* ---------- .ofproj persistence */

void openforge_dn_write_ofproj(FILE *f, struct openforge_day_night_state const *dn)
{
	if (!f || !dn)
		return;
	fprintf(f, "ENV_DAYNIGHT|%d|%d|%d|%.1f|%.2f|%.1f|%.1f|%d|%.2f|%d|%d|%d|%d|%d|%d\n",
		dn->enabled, dn->mode, dn->palette,
		dn->cycle_period_sec, dn->start_time_hours,
		dn->orbit_azimuth_deg, dn->orbit_tilt_deg,
		dn->dynamic_sun_light, dn->dynamic_light_intensity,
		dn->auto_twilight_lightmap, dn->screen_mood_tint,
		dn->auto_night_lamps, dn->sky_extras, dn->preview_speed_idx,
		dn->lighting_style);
	fprintf(f, "ENV_DAYNIGHT_SKIES|%s|%s|%.1f|%.1f|%.1f|%.1f|%.1f|%.1f|%d\n",
		dn->night_sky_tag_path, dn->night_sky_source_map,
		dn->day_sky_yaw_deg, dn->day_sky_pitch_deg, dn->day_sky_roll_deg,
		dn->night_sky_yaw_deg, dn->night_sky_pitch_deg, dn->night_sky_roll_deg,
		dn->night_sky_spin ? 1 : 0);
}

static int dn_split_pipes(char const *line, char toks[12][264], int max_toks)
{
	int count = 0;
	char const *p = line;
	while (count < max_toks)
	{
		char const *bar = strchr(p, '|');
		size_t len = bar ? (size_t)(bar - p) : strlen(p);
		while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == '\n'))
			len--;
		if (len >= 264u) len = 263u;
		memcpy(toks[count], p, len);
		toks[count][len] = '\0';
		count++;
		if (!bar)
			break;
		p = bar + 1;
	}
	return count;
}

int openforge_dn_parse_ofproj_line(char const *line, struct openforge_day_night_state *dn)
{
	int en, mode, pal, dyn, auto_lm, mood, lamps, extras = 0, spd = 2, lstyle = -1;
	float period, start_h, az, tilt, dyn_int;
	int n;
	if (!line || !dn)
		return 0;
	if (strncmp(line, "ENV_DAYNIGHT_SKIES|", 19) == 0)
	{
		char toks[12][264];
		int tc = dn_split_pipes(line + 19, toks, 12);
		if (tc < 9)
			return 0;
		snprintf(dn->night_sky_tag_path, sizeof(dn->night_sky_tag_path), "%s", toks[0]);
		snprintf(dn->night_sky_source_map, sizeof(dn->night_sky_source_map), "%s", toks[1]);
		dn->day_sky_yaw_deg = dn_clampf((float)atof(toks[2]), -180.0f, 180.0f);
		dn->day_sky_pitch_deg = dn_clampf((float)atof(toks[3]), -90.0f, 90.0f);
		dn->day_sky_roll_deg = dn_clampf((float)atof(toks[4]), -180.0f, 180.0f);
		dn->night_sky_yaw_deg = dn_clampf((float)atof(toks[5]), -180.0f, 180.0f);
		dn->night_sky_pitch_deg = dn_clampf((float)atof(toks[6]), -90.0f, 90.0f);
		dn->night_sky_roll_deg = dn_clampf((float)atof(toks[7]), -180.0f, 180.0f);
		dn->night_sky_spin = atoi(toks[8]) ? 1 : 0;
		return 1;
	}
	if (strncmp(line, "ENV_DAYNIGHT|", 13) != 0)
		return 0;
	n = sscanf(line + 13, "%d|%d|%d|%f|%f|%f|%f|%d|%f|%d|%d|%d|%d|%d|%d",
		&en, &mode, &pal, &period, &start_h, &az, &tilt,
		&dyn, &dyn_int, &auto_lm, &mood, &lamps, &extras, &spd, &lstyle);
	if (n < 12)
		return 0;
	dn->enabled = en ? 1 : 0;
	dn->mode = (mode >= 0 && mode < OF_DN_MODE_COUNT) ? mode : OF_DN_MODE_FULL_CYCLE;
	dn->palette = (pal >= 0 && pal < OF_DN_PALETTE_COUNT) ? pal : 0;
	dn->cycle_period_sec = dn_clampf(period, OF_DN_MIN_PERIOD_SEC, OF_DN_MAX_PERIOD_SEC);
	dn->start_time_hours = dn_wrap_hour(start_h);
	dn->orbit_azimuth_deg = (float)fmod((double)az + 360.0, 360.0);
	dn->orbit_tilt_deg = dn_clampf(tilt, 5.0f, 65.0f);
	dn->dynamic_sun_light = dyn ? 1 : 0;
	dn->dynamic_light_intensity = dn_clampf(dyn_int, 0.2f, 2.0f);
	dn->auto_twilight_lightmap = auto_lm ? 1 : 0;
	dn->screen_mood_tint = (mood >= 0 && mood <= 2) ? mood : OF_DN_MOOD_SUBTLE;
	dn->auto_night_lamps = lamps ? 1 : 0;
	dn->sky_extras = (extras >= 0 && extras <= 2) ? extras : OF_DN_EXTRAS_ALL;
	dn->preview_speed_idx = (spd >= 0 && spd <= 4) ? spd : 2;
	if (n >= 15 && lstyle >= 0 && lstyle < OF_DN_LIGHT_STYLE_COUNT)
	{
		dn->lighting_style = lstyle;
		dn->dynamic_sun_light = (lstyle != OF_DN_LIGHT_SKY_ONLY) ? 1 : 0;
	}
	else
	{
		dn->lighting_style = dn->dynamic_sun_light ? OF_DN_LIGHT_DARK_SUN_MOON : OF_DN_LIGHT_SKY_ONLY;
	}
	return 1;
}

/* ---------- vanilla HaloScript generator */

int openforge_dn_needs_hs(struct openforge_day_night_state const *dn)
{
	if (!dn || !dn->enabled)
		return 0;
	return ((dn->dynamic_sun_light && dn->lighting_style != OF_DN_LIGHT_SKY_ONLY) ||
		dn->screen_mood_tint != OF_DN_MOOD_OFF) ? 1 : 0;
}

size_t openforge_dn_generate_hs(struct openforge_day_night_state const *dn, char *out_buf, size_t out_cap)
{
	float period, quarter_sec, tint_amt, start_h, next_edge, delay_h;
	int quarter_ticks, half_ticks, init_delay_ticks, start_is_day;
	int written = 0;

	if (!out_buf || out_cap == 0)
		return 0;
	out_buf[0] = '\0';
	if (!openforge_dn_needs_hs(dn))
		return 0;

	period = dn_clampf(dn->cycle_period_sec, OF_DN_MIN_PERIOD_SEC, OF_DN_MAX_PERIOD_SEC);
	quarter_sec = period * 0.25f;
	quarter_ticks = (int)(quarter_sec * 30.0f);
	if (quarter_ticks < 30) quarter_ticks = 30;
	half_ticks = (int)(period * 0.5f * 30.0f);
	if (half_ticks < 60) half_ticks = 60;
	start_h = dn_wrap_hour(dn->start_time_hours);
	start_is_day = (start_h >= 6.0f && start_h < 18.0f) ? 1 : 0;
	next_edge = start_is_day ? 18.0f : ((start_h < 6.0f) ? 6.0f : 30.0f);
	delay_h = next_edge - start_h;
	if (delay_h < 0.05f) delay_h = 0.05f;
	init_delay_ticks = (int)((delay_h / 24.0f) * period * 30.0f);
	if (init_delay_ticks < 15) init_delay_ticks = 15;
	tint_amt = (dn->screen_mood_tint == OF_DN_MOOD_CINEMATIC) ? 0.34f : 0.16f;

	written += snprintf(out_buf + written, out_cap - (size_t)written,
		"\n; --- OpenForge 1-Click Dynamic Day/Night Cycle (vanilla CE compatible) ---\n");

	if (dn->dynamic_sun_light && dn->lighting_style != OF_DN_LIGHT_SKY_ONLY && (size_t)written + 512u < out_cap)
	{
		written += snprintf(out_buf + written, out_cap - (size_t)written,
			"(script startup of_dn_init\n"
			"  (device_group_set of_dn_cycle_grp 1.0)\n"
			"  (device_group_set of_dn_sun_pwr_grp %s)\n"
			")\n"
			"(script continuous of_dn_sun_pwr_loop\n"
			"  (sleep %d)\n"
			"  (device_group_set of_dn_sun_pwr_grp %s)\n"
			"  (sleep %d)\n"
			"  (device_group_set of_dn_sun_pwr_grp %s)\n"
			"  (sleep %d)\n"
			")\n",
			start_is_day ? "1.0" : "0.0",
			init_delay_ticks,
			start_is_day ? "0.0" : "1.0",
			half_ticks,
			start_is_day ? "1.0" : "0.0",
			half_ticks > init_delay_ticks ? (half_ticks - init_delay_ticks) : 15);
	}

	if (dn->screen_mood_tint != OF_DN_MOOD_OFF && (size_t)written + 768u < out_cap)
	{
		written += snprintf(out_buf + written, out_cap - (size_t)written,
			"(script continuous of_dn_mood_loop\n"
			"  (cinematic_screen_effect_start true)\n"
			"  (cinematic_screen_effect_set_filter_desaturation_tint 0.96 0.72 0.48)\n"
			"  (cinematic_screen_effect_set_filter 0.0 0.0 %.2f %.2f false %.1f)\n"
			"  (sleep %d)\n"
			"  (cinematic_screen_effect_set_filter_desaturation_tint 1.00 1.00 1.00)\n"
			"  (cinematic_screen_effect_set_filter 0.0 0.0 0.0 0.0 false %.1f)\n"
			"  (sleep %d)\n"
			"  (cinematic_screen_effect_set_filter_desaturation_tint 1.00 0.56 0.28)\n"
			"  (cinematic_screen_effect_set_filter 0.0 0.0 %.2f %.2f false %.1f)\n"
			"  (sleep %d)\n"
			"  (cinematic_screen_effect_set_filter_desaturation_tint 0.22 0.34 0.68)\n"
			"  (cinematic_screen_effect_set_filter 0.0 0.0 %.2f %.2f false %.1f)\n"
			"  (sleep %d)\n"
			")\n",
			tint_amt * 0.6f, tint_amt * 0.6f, quarter_sec, quarter_ticks,
			quarter_sec, quarter_ticks,
			tint_amt * 0.85f, tint_amt * 0.85f, quarter_sec, quarter_ticks,
			tint_amt, tint_amt, quarter_sec, quarter_ticks);
	}

	if (written < 0) written = 0;
	if ((size_t)written >= out_cap) written = (int)(out_cap - 1u);
	return (size_t)written;
}

/* ---------- CE v609 baking helpers */

static int32_t dn_bake_ce_bitmap(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off,
	char const *tag_path,
	int width,
	int height,
	uint32_t const *argb_pixels)
{
	uint32_t raw_foff = 0u;
	uint32_t pixel_bytes = (uint32_t)(width * height * 4);
	uint32_t def_foff, seq_foff, bmp_foff;
	uint32_t toff, tag_base, handle = 0xFFFFFFFFu, naddr = 0u;
	int32_t idx;

	if (!openforge_cb_splice_pre_tag_media(out, io_tag_data_offset, argb_pixels, pixel_bytes, &raw_foff))
		return -1;
	toff = *io_tag_data_offset;
	tag_base = openforge_cb_active_tag_base();

	def_foff = openforge_cb_buf_alloc(out, 0x6Cu, 4u);
	seq_foff = openforge_cb_buf_alloc(out, 0x40u, 4u);
	bmp_foff = openforge_cb_buf_alloc(out, 0x30u, 4u);
	if (!def_foff || !seq_foff || !bmp_foff)
		return -1;
	memset(out->data + def_foff, 0, 0x6Cu);
	memset(out->data + seq_foff, 0, 0x40u);
	memset(out->data + bmp_foff, 0, 0x30u);

	idx = openforge_cb_alloc_custom_tag(out, toff, scnr_off, 'bitm', 0xFFFFFFFFu, 0xFFFFFFFFu, tag_path, def_foff, &handle, &naddr);
	if (idx < 0)
		return -1;

	dn_w16(out->data + def_foff + 0x00u, 0u); /* _bitmap_type_2d */
	dn_w16(out->data + def_foff + 0x02u, 0u); /* 32-bit color */
	dn_w16(out->data + def_foff + 0x1Au, (uint16_t)width);
	dn_w16(out->data + def_foff + 0x1Cu, (uint16_t)height);
	dn_w32(out->data + def_foff + 0x54u, 1u);
	dn_w32(out->data + def_foff + 0x58u, tag_base + (seq_foff - toff));
	dn_w32(out->data + def_foff + 0x60u, 1u);
	dn_w32(out->data + def_foff + 0x64u, tag_base + (bmp_foff - toff));

	snprintf((char *)(out->data + seq_foff), 32, "default");
	dn_w16(out->data + seq_foff + 0x20u, 0u);
	dn_w16(out->data + seq_foff + 0x22u, 1u);

	dn_w32(out->data + bmp_foff + 0x00u, 'bitm');
	dn_w16(out->data + bmp_foff + 0x04u, (uint16_t)width);
	dn_w16(out->data + bmp_foff + 0x06u, (uint16_t)height);
	dn_w16(out->data + bmp_foff + 0x08u, 1u);
	dn_w16(out->data + bmp_foff + 0x0Au, 0u);  /* _bitmap_type_2d */
	dn_w16(out->data + bmp_foff + 0x0Cu, 11u); /* _bitmap_format_a8r8g8b8 */
	dn_w16(out->data + bmp_foff + 0x0Eu, 0x0081u); /* _bitmap_has_power_of_two_dimensions_bit | _bitmap_cached_bit */
	dn_w32(out->data + bmp_foff + 0x18u, raw_foff);
	dn_w32(out->data + bmp_foff + 0x1Cu, pixel_bytes);
	dn_w32(out->data + bmp_foff + 0x20u, handle);
	dn_w32(out->data + bmp_foff + 0x24u, 0xFFFFFFFFu);

	return idx;
}

static void dn_write_ce_tagref(struct forge_byte_buf *out, uint32_t toff, uint32_t ref_foff, uint32_t grp, int32_t tag_idx)
{
	if (tag_idx < 0)
	{
		dn_w32(out->data + ref_foff + 0x00u, grp);
		dn_w32(out->data + ref_foff + 0x04u, 0u);
		dn_w32(out->data + ref_foff + 0x08u, 0u);
		dn_w32(out->data + ref_foff + 0x0Cu, 0xFFFFFFFFu);
		return;
	}
	{
		uint32_t io = toff + 0x28u + (uint32_t)tag_idx * 32u;
		dn_w32(out->data + ref_foff + 0x00u, grp);
		dn_w32(out->data + ref_foff + 0x04u, dn_r32(out->data + io + 0x10u));
		dn_w32(out->data + ref_foff + 0x08u, 0u);
		dn_w32(out->data + ref_foff + 0x0Cu, dn_r32(out->data + io + 0x0Cu));
	}
}

static int32_t dn_bake_ce_schi(
	struct forge_byte_buf *out,
	uint32_t toff,
	uint32_t scnr_off,
	char const *path,
	short blend_fn,
	int32_t map0_idx,
	float u0_scale,
	float u0_period,
	float u0_phase_sec,
	float v0_period,
	int v0_clamp,
	int32_t map1_idx,
	float u1_period,
	float u1_phase_sec,
	float v1_offset)
{
	uint32_t tag_base = openforge_cb_active_tag_base();
	int mcnt = (map1_idx >= 0) ? 2 : 1;
	uint32_t def_foff = openforge_cb_buf_alloc(out, 0x6Cu, 4u);
	uint32_t maps_foff = openforge_cb_buf_alloc(out, (uint32_t)mcnt * 0xDCu, 4u);
	uint32_t h = 0xFFFFFFFFu, na = 0u;
	if (!def_foff || !maps_foff) return -1;
	memset(out->data + def_foff, 0, 0x6Cu);
	memset(out->data + maps_foff, 0, (size_t)mcnt * 0xDCu);
	openforge_cb_init_schema_null_refs(out, toff, 'schi', def_foff);
	dn_w16(out->data + def_foff + 0x24u, 6u);
	out->data[def_foff + 0x29u] = 0x04u; /* _shader_transparent_flag_two_sided_bit */
	dn_w16(out->data + def_foff + 0x2Cu, (uint16_t)blend_fn);
	dn_w32(out->data + def_foff + 0x38u, 0xFFFFFFFFu);
	dn_w32(out->data + def_foff + 0x54u, (uint32_t)mcnt);
	dn_w32(out->data + def_foff + 0x58u, tag_base + (maps_foff - toff));

	if (v0_clamp == 2)
		dn_w16(out->data + maps_foff + 0x00u, 0x000Cu); /* u_clamped | v_clamped */
	else if (v0_clamp)
		dn_w16(out->data + maps_foff + 0x00u, 0x0008u); /* _shader_transparent_chicago_map_flag_v_clamped_bit */
	dn_wf32(out->data + maps_foff + 0x54u, u0_scale);
	dn_wf32(out->data + maps_foff + 0x58u, u0_scale);
	/* In shader_transparent_chicago_create(), map[0]'s functions govern combining map[1] onto map[0].
	   _shader_function_multiply == 2 (4 is add). */
	dn_w16(out->data + maps_foff + 0x2Cu, (uint16_t)(map1_idx >= 0 ? 2u : 0u));
	dn_w16(out->data + maps_foff + 0x2Eu, (uint16_t)(map1_idx >= 0 ? 2u : 0u));
	dn_write_ce_tagref(out, toff, maps_foff + 0x6Cu, 'bitm', map0_idx);
	if (u0_period > 0.0f)
	{
		dn_w16(out->data + maps_foff + 0xA4u + 0x02u, 6u);
		dn_wf32(out->data + maps_foff + 0xA4u + 0x04u, u0_period);
		dn_wf32(out->data + maps_foff + 0xA4u + 0x08u, u0_phase_sec);
		dn_wf32(out->data + maps_foff + 0xA4u + 0x0Cu, 1.0f);
	}
	if (v0_period > 0.0f)
	{
		dn_w16(out->data + maps_foff + 0xA4u + 0x12u, 6u);
		dn_wf32(out->data + maps_foff + 0xA4u + 0x14u, v0_period);
		dn_wf32(out->data + maps_foff + 0xA4u + 0x1Cu, 1.0f);
	}
	if (map1_idx >= 0)
	{
		uint32_t m1 = maps_foff + 0xDCu;
		dn_w16(out->data + m1 + 0x00u, 0x0008u); /* v clamped only, U wraps cleanly across 24h */
		dn_w16(out->data + m1 + 0x2Cu, 0u);
		dn_w16(out->data + m1 + 0x2Eu, 0u);
		dn_wf32(out->data + m1 + 0x54u, 0.0f);
		dn_wf32(out->data + m1 + 0x58u, 0.0f);
		dn_wf32(out->data + m1 + 0x60u, v1_offset);
		dn_write_ce_tagref(out, toff, m1 + 0x6Cu, 'bitm', map1_idx);
		dn_w16(out->data + m1 + 0xA4u + 0x02u, 6u);
		dn_wf32(out->data + m1 + 0xA4u + 0x04u, u1_period);
		dn_wf32(out->data + m1 + 0xA4u + 0x08u, u1_phase_sec);
		dn_wf32(out->data + m1 + 0xA4u + 0x0Cu, 1.0f);
	}
	return openforge_cb_alloc_custom_tag(out, toff, scnr_off, 'schi', 'shdr', 0xFFFFFFFFu, path, def_foff, &h, &na);
}

static int32_t dn_bake_ce_omni_light(
	struct forge_byte_buf *out,
	uint32_t toff,
	uint32_t scnr_off,
	char const *path,
	float light_radius,
	float const upper_rgb[3],
	int32_t flare_idx,
	uint32_t flare_naddr,
	unsigned long extra_flags)
{
	uint32_t l_foff = openforge_cb_buf_alloc(out, 0x160u, 4u);
	uint32_t h = 0xFFFFFFFFu, na = 0u;
	if (!l_foff)
		return -1;
	memset(out->data + l_foff, 0, 0x160u);
	openforge_cb_init_schema_null_refs(out, toff, 'ligh', l_foff);

	dn_w32(out->data + l_foff + 0x00u, 1u | (uint32_t)extra_flags); /* _light_definition_dynamic_bit | extra */
	dn_wf32(out->data + l_foff + 0x04u, light_radius);
	dn_wf32(out->data + l_foff + 0x08u, 1.0f);
	dn_wf32(out->data + l_foff + 0x0Cu, 1.0f);
	dn_wf32(out->data + l_foff + 0x10u, DN_PI);  /* omni falloff_angle */
	dn_wf32(out->data + l_foff + 0x14u, DN_PI);  /* omni cutoff_angle */
	dn_wf32(out->data + l_foff + 0x1Cu, -1.0f);  /* runtime_cosine_falloff_angle = -1 -> omni */
	dn_wf32(out->data + l_foff + 0x20u, -1.0f);  /* runtime_cosine_cutoff_angle = -1 -> omni */
	dn_wf32(out->data + l_foff + 0x24u, 1.0f);   /* specular_radius_multiplier */
	dn_wf32(out->data + l_foff + 0x28u, 0.0f);   /* runtime_sine_cutoff_angle */
	dn_wf32(out->data + l_foff + 0x38u, 1.0f);
	dn_wf32(out->data + l_foff + 0x3Cu, 0.0f);
	dn_wf32(out->data + l_foff + 0x40u, 0.0f);
	dn_wf32(out->data + l_foff + 0x44u, 0.0f);
	dn_wf32(out->data + l_foff + 0x48u, 1.0f);
	dn_wf32(out->data + l_foff + 0x4Cu, dn_clampf(upper_rgb[0], 0.0f, 1.0f));
	dn_wf32(out->data + l_foff + 0x50u, dn_clampf(upper_rgb[1], 0.0f, 1.0f));
	dn_wf32(out->data + l_foff + 0x54u, dn_clampf(upper_rgb[2], 0.0f, 1.0f));
	dn_wf32(out->data + l_foff + 0x90u, 1.0f);   /* gel.yaw_period (avoid div/0 NaN!) */
	dn_wf32(out->data + l_foff + 0x98u, 1.0f);   /* gel.roll_period */
	dn_wf32(out->data + l_foff + 0xA0u, 1.0f);   /* gel.pitch_period */
	if (flare_idx >= 0)
	{
		dn_write_ce_tagref(out, toff, l_foff + 0xACu, 'lens', flare_idx);
		if (flare_naddr)
			dn_w32(out->data + l_foff + 0xACu + 0x04u, flare_naddr);
	}
	dn_wf32(out->data + l_foff + 0xF4u, 0.0f);   /* persistent attached light */
	return openforge_cb_alloc_custom_tag(out, toff, scnr_off, 'ligh', 0xFFFFFFFFu, 0xFFFFFFFFu, path, l_foff, &h, &na);
}

static void dn_read_bsp_bounds(
	struct forge_byte_buf const *out,
	uint32_t toff,
	uint32_t scnr_foff,
	float *out_cx,
	float *out_cy,
	float *out_min_z,
	float *out_max_z,
	float *out_span)
{
	float cx = 0.0f, cy = 0.0f, min_z = 0.0f, max_z = 10.0f, span = 80.0f;
	uint32_t bsp_blk = scnr_foff + (uint32_t)offsetof(struct scenario, structure_bsp_references);
	uint32_t tag_base = openforge_cb_active_tag_base();
	if (bsp_blk + 8u <= out->size)
	{
		int32_t bsp_cnt = (int32_t)dn_r32(out->data + bsp_blk);
		uint32_t bsp_va = dn_r32(out->data + bsp_blk + 4u);
		if (bsp_cnt > 0 && bsp_va >= tag_base)
		{
			uint32_t beo = toff + (bsp_va - tag_base);
			if (beo + 12u <= out->size)
			{
				uint32_t bf = dn_r32(out->data + beo + 0x00u);
				uint32_t bs = dn_r32(out->data + beo + 0x04u);
				uint32_t bva = dn_r32(out->data + beo + 0x08u);
				if (bf + 4u <= out->size && bs >= sizeof(struct structure_bsp))
				{
					uint32_t rva = dn_r32(out->data + bf);
					if (rva >= bva && (rva - bva) + sizeof(struct structure_bsp) <= bs &&
						bf + (rva - bva) + sizeof(struct structure_bsp) <= out->size)
					{
						uint32_t wb = bf + (rva - bva) + (uint32_t)offsetof(struct structure_bsp, world_bounds);
						float x0, x1, y0, y1, z0, z1, dx, dy;
						memcpy(&x0, out->data + wb + 0x00u, 4u);
						memcpy(&x1, out->data + wb + 0x04u, 4u);
						memcpy(&y0, out->data + wb + 0x08u, 4u);
						memcpy(&y1, out->data + wb + 0x0Cu, 4u);
						memcpy(&z0, out->data + wb + 0x10u, 4u);
						memcpy(&z1, out->data + wb + 0x14u, 4u);
						dx = x1 - x0;
						dy = y1 - y0;
						if (dx > 1.0f && dy > 1.0f && dx < 5000.0f && dy < 5000.0f && z1 > z0)
						{
							cx = 0.5f * (x0 + x1);
							cy = 0.5f * (y0 + y1);
							min_z = z0;
							max_z = z1;
							span = (dx > dy) ? dx : dy;
						}
					}
				}
			}
		}
	}
	*out_cx = cx;
	*out_cy = cy;
	*out_min_z = min_z;
	*out_max_z = max_z;
	*out_span = span;
}

static int32_t dn_find_any_existing_shader(
	struct forge_byte_buf const *out,
	uint32_t toff,
	uint32_t *out_group)
{
	int32_t tcnt, i;
	if (toff + 0x28u > out->size)
		return -1;
	tcnt = (int32_t)dn_r32(out->data + toff + 0x0Cu);
	for (i = 0; i < tcnt && toff + 0x28u + (uint32_t)(i + 1) * 32u <= out->size; i++)
	{
		uint32_t grp = dn_r32(out->data + toff + 0x28u + (uint32_t)i * 32u);
		if (grp == 'soso' || grp == 'schi')
		{
			if (out_group) *out_group = grp;
			return i;
		}
	}
	return -1;
}

static int32_t dn_bake_ce_sun_rig_mod2(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off,
	float arm_radius,
	int32_t rig_shdr_idx,
	uint32_t rig_shdr_grp)
{
	uint8_t verts[3 * 68];
	uint16_t indices[3];
	uint32_t vrel = 0u, irel = 0u;
	uint32_t toff, tag_base;
	uint32_t m_foff, nodes_foff, mkrs_foff, minst_foff, reg_foff, perm_foff, geom_foff, prts_foff, shdr_foff;
	uint32_t h = 0xFFFFFFFFu, na = 0u;
	int i;

	/* Single degenerate zero-area triangle on node 0 so 0 pixels draw while tag_validate stays happy. */
	for (i = 0; i < 3; i++)
		dn_write_vert68(verts + (size_t)i * 68u, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0);
	indices[0] = 0u;
	indices[1] = 1u;
	indices[2] = 2u;

	if (!openforge_cb_splice_model_raw(
			out, io_tag_data_offset,
			verts, (uint32_t)sizeof(verts),
			indices, (uint32_t)sizeof(indices),
			&vrel, &irel))
		return -1;

	toff = *io_tag_data_offset;
	tag_base = openforge_cb_active_tag_base();

	m_foff = openforge_cb_buf_alloc(out, 0xE8u, 4u);
	nodes_foff = openforge_cb_buf_alloc(out, 2u * 0x9Cu, 4u);
	mkrs_foff = openforge_cb_buf_alloc(out, 2u * 0x40u, 4u);
	minst_foff = openforge_cb_buf_alloc(out, 2u * 0x20u, 4u);
	reg_foff = openforge_cb_buf_alloc(out, 0x4Cu, 4u);
	perm_foff = openforge_cb_buf_alloc(out, 0x58u, 4u);
	geom_foff = openforge_cb_buf_alloc(out, 0x30u, 4u);
	prts_foff = openforge_cb_buf_alloc(out, 0x84u, 4u);
	shdr_foff = openforge_cb_buf_alloc(out, 0x20u, 4u);
	if (!m_foff || !nodes_foff || !mkrs_foff || !minst_foff || !reg_foff || !perm_foff || !geom_foff || !prts_foff || !shdr_foff)
		return -1;

	memset(out->data + m_foff, 0, 0xE8u);
	memset(out->data + nodes_foff, 0, 2u * 0x9Cu);
	memset(out->data + mkrs_foff, 0, 2u * 0x40u);
	memset(out->data + minst_foff, 0, 2u * 0x20u);
	memset(out->data + reg_foff, 0, 0x4Cu);
	memset(out->data + perm_foff, 0, 0x58u);
	memset(out->data + geom_foff, 0, 0x30u);
	memset(out->data + prts_foff, 0, 0x84u);
	memset(out->data + shdr_foff, 0, 0x20u);

	/* Node 0: rig_root */
	snprintf((char *)(out->data + nodes_foff + 0 * 0x9Cu), 32, "rig_root");
	dn_w16(out->data + nodes_foff + 0 * 0x9Cu + 0x20u, 0xFFFFu);
	dn_w16(out->data + nodes_foff + 0 * 0x9Cu + 0x22u, 1u);
	dn_w16(out->data + nodes_foff + 0 * 0x9Cu + 0x24u, 0xFFFFu);
	dn_wf32(out->data + nodes_foff + 0 * 0x9Cu + 0x40u, 1.0f);
	dn_write_ce_node_identity_inv(out->data + nodes_foff + 0 * 0x9Cu);
	/* Node 1: sun_arm (child of 0) */
	snprintf((char *)(out->data + nodes_foff + 1 * 0x9Cu), 32, "sun_arm");
	dn_w16(out->data + nodes_foff + 1 * 0x9Cu + 0x20u, 0xFFFFu);
	dn_w16(out->data + nodes_foff + 1 * 0x9Cu + 0x22u, 0xFFFFu);
	dn_w16(out->data + nodes_foff + 1 * 0x9Cu + 0x24u, 0u);
	dn_wf32(out->data + nodes_foff + 1 * 0x9Cu + 0x40u, 1.0f);
	dn_write_ce_node_identity_inv(out->data + nodes_foff + 1 * 0x9Cu);

	/* Markers MUST be sorted alphabetically for model_find_marker() binary search */
	/* Marker 0 "moon_light" on node 1 at (-arm_radius, 0, 0) */
	snprintf((char *)(out->data + mkrs_foff + 0 * 0x40u), 32, "moon_light");
	dn_w32(out->data + mkrs_foff + 0 * 0x40u + 0x34u, 1u);
	dn_w32(out->data + mkrs_foff + 0 * 0x40u + 0x38u, tag_base + (minst_foff - toff));
	out->data[minst_foff + 0 * 0x20u + 0x02u] = 1u;
	dn_wf32(out->data + minst_foff + 0 * 0x20u + 0x04u, -arm_radius);
	dn_wf32(out->data + minst_foff + 0 * 0x20u + 0x1Cu, 1.0f);

	/* Marker 1 "sun_light" on node 1 at (+arm_radius, 0, 0) */
	snprintf((char *)(out->data + mkrs_foff + 1 * 0x40u), 32, "sun_light");
	dn_w32(out->data + mkrs_foff + 1 * 0x40u + 0x34u, 1u);
	dn_w32(out->data + mkrs_foff + 1 * 0x40u + 0x38u, tag_base + (minst_foff + 0x20u - toff));
	out->data[minst_foff + 1 * 0x20u + 0x02u] = 1u;
	dn_wf32(out->data + minst_foff + 1 * 0x20u + 0x04u, arm_radius);
	dn_wf32(out->data + minst_foff + 1 * 0x20u + 0x18u, 1.0f);
	dn_wf32(out->data + minst_foff + 1 * 0x20u + 0x1Cu, 0.0f);

	snprintf((char *)(out->data + reg_foff), 32, "default");
	dn_w32(out->data + reg_foff + 0x40u, 1u);
	dn_w32(out->data + reg_foff + 0x44u, tag_base + (perm_foff - toff));
	snprintf((char *)(out->data + perm_foff), 32, "default");

	/* Part 0 (CE custom_edition_model_part = 0x84 bytes) */
	dn_w16(out->data + prts_foff + 0x04u, 0u); /* shader_index */
	out->data[prts_foff + 0x06u] = 0xFFu;
	out->data[prts_foff + 0x07u] = 0xFFu;
	dn_w16(out->data + prts_foff + 0x08u, 0u); /* node 0 */
	dn_w16(out->data + prts_foff + 0x0Au, 0u);
	dn_wf32(out->data + prts_foff + 0x0Cu, 1.0f);
	dn_w16(out->data + prts_foff + 0x44u, 1u); /* TRIANGLE_BUFFER_TYPE_PRECOMPILED_STRIP */
	dn_w32(out->data + prts_foff + 0x48u, 1u); /* 3 indices -> 1 triangle */
	dn_w32(out->data + prts_foff + 0x4Cu, irel);
	dn_w16(out->data + prts_foff + 0x54u, 4u); /* VERTEX_TYPE_MODEL_UNCOMPRESSED */
	dn_w32(out->data + prts_foff + 0x58u, 3u);
	dn_w32(out->data + prts_foff + 0x64u, vrel);

	dn_w32(out->data + geom_foff + 0x24u, 1u);
	dn_w32(out->data + geom_foff + 0x28u, tag_base + (prts_foff - toff));

	dn_write_ce_tagref(out, toff, shdr_foff, rig_shdr_grp, rig_shdr_idx);

	dn_w32(out->data + m_foff + 0x04u, 0x0F0F5001u);
	dn_wf32(out->data + m_foff + 0x30u, 1.0f);
	dn_wf32(out->data + m_foff + 0x34u, 1.0f);
	dn_w32(out->data + m_foff + 0xACu, 2u);
	dn_w32(out->data + m_foff + 0xB0u, tag_base + (mkrs_foff - toff));
	dn_w32(out->data + m_foff + 0xB8u, 2u);
	dn_w32(out->data + m_foff + 0xBCu, tag_base + (nodes_foff - toff));
	dn_w32(out->data + m_foff + 0xC4u, 1u);
	dn_w32(out->data + m_foff + 0xC8u, tag_base + (reg_foff - toff));
	dn_w32(out->data + m_foff + 0xD0u, 1u);
	dn_w32(out->data + m_foff + 0xD4u, tag_base + (geom_foff - toff));
	dn_w32(out->data + m_foff + 0xDCu, 1u);
	dn_w32(out->data + m_foff + 0xE0u, tag_base + (shdr_foff - toff));

	return openforge_cb_alloc_custom_tag(out, toff, scnr_off, 'mod2', 0xFFFFFFFFu, 0xFFFFFFFFu, DN_RIG_MOD_PATH, m_foff, &h, &na);
}

static int32_t dn_bake_ce_sun_rig_antr(
	struct forge_byte_buf *out,
	uint32_t toff,
	uint32_t scnr_off,
	struct openforge_day_night_state const *dn)
{
	uint32_t tag_base = openforge_cb_active_tag_base();
	uint32_t ag_foff = openforge_cb_buf_alloc(out, 0x80u, 4u);
	uint32_t da_foff = openforge_cb_buf_alloc(out, 0x60u, 4u);
	uint32_t dai_foff = openforge_cb_buf_alloc(out, 4u, 4u);
	uint32_t an_foff = openforge_cb_buf_alloc(out, 2u * 0x40u, 4u);
	uint32_t a_foff = openforge_cb_buf_alloc(out, 0xB4u, 4u);
	uint32_t fd_foff = openforge_cb_buf_alloc(out, (uint32_t)OF_DN_ANIM_FRAMES * 8u, 4u);
	uint32_t h = 0xFFFFFFFFu, na = 0u;
	if (!ag_foff || !da_foff || !dai_foff || !an_foff || !a_foff || !fd_foff)
		return -1;

	memset(out->data + ag_foff, 0, 0x80u);
	memset(out->data + da_foff, 0, 0x60u);
	memset(out->data + dai_foff, 0, 4u);
	memset(out->data + an_foff, 0, 2u * 0x40u);
	memset(out->data + a_foff, 0, 0xB4u);
	dn_build_rig_antr_frames(dn, OF_DN_ANIM_FRAMES, out->data + fd_foff);

	/* device_animations[0].animations[0] = 0 (_device_animation_position -> anim 0) */
	dn_w16(out->data + dai_foff, 0u);
	dn_w32(out->data + da_foff + 0x54u, 1u);
	dn_w32(out->data + da_foff + 0x58u, tag_base + (dai_foff - toff));

	snprintf((char *)(out->data + an_foff + 0 * 0x40u), 32, "rig_root");
	dn_w16(out->data + an_foff + 0 * 0x40u + 0x20u, 0xFFFFu);
	dn_w16(out->data + an_foff + 0 * 0x40u + 0x22u, 1u);
	dn_w16(out->data + an_foff + 0 * 0x40u + 0x24u, 0xFFFFu);
	snprintf((char *)(out->data + an_foff + 1 * 0x40u), 32, "sun_arm");
	dn_w16(out->data + an_foff + 1 * 0x40u + 0x20u, 0xFFFFu);
	dn_w16(out->data + an_foff + 1 * 0x40u + 0x22u, 0xFFFFu);
	dn_w16(out->data + an_foff + 1 * 0x40u + 0x24u, 0u);

	snprintf((char *)(out->data + a_foff), 32, "device position");
	dn_w16(out->data + a_foff + 0x20u, 1u); /* _animation_overlay */
	dn_w16(out->data + a_foff + 0x22u, OF_DN_ANIM_FRAMES);
	dn_w16(out->data + a_foff + 0x24u, 8u); /* 1 rotating node * 8-byte quat */
	dn_w32(out->data + a_foff + 0x28u, 0x0F0F5001u);
	dn_w16(out->data + a_foff + 0x2Cu, 2u);
	dn_w16(out->data + a_foff + 0x38u, 0xFFFFu);
	dn_w16(out->data + a_foff + 0x3Cu, 0xFFFFu);
	dn_w16(out->data + a_foff + 0x42u, 0xFFFFu);
	dn_w32(out->data + a_foff + 0x6Cu, 0x02u); /* node 1 rotates */
	dn_w32(out->data + a_foff + 0xA0u, (uint32_t)(OF_DN_ANIM_FRAMES * 8u));
	dn_w32(out->data + a_foff + 0xACu, tag_base + (fd_foff - toff));

	dn_w32(out->data + ag_foff + 0x30u, 1u); /* device_animations.count */
	dn_w32(out->data + ag_foff + 0x34u, tag_base + (da_foff - toff));
	dn_w32(out->data + ag_foff + 0x68u, 2u); /* nodes.count */
	dn_w32(out->data + ag_foff + 0x6Cu, tag_base + (an_foff - toff));
	dn_w32(out->data + ag_foff + 0x74u, 1u); /* animations.count */
	dn_w32(out->data + ag_foff + 0x78u, tag_base + (a_foff - toff));

	return openforge_cb_alloc_custom_tag(out, toff, scnr_off, 'antr', 0xFFFFFFFFu, 0xFFFFFFFFu, DN_RIG_ANTR_PATH, ag_foff, &h, &na);
}

/* Clone stock CE sky + mod2 + antr to orbit the stock sun's lens flare (+ optional moon billboard) */
static int dn_bake_ce_keep_sky_animated(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off,
	struct openforge_day_night_state const *dn,
	int32_t moon_shdr_idx)
{
	uint32_t toff = *io_tag_data_offset;
	uint32_t tag_base = openforge_cb_active_tag_base();
	uint32_t scnr_foff = toff + scnr_off;
	int32_t sref_cnt;
	uint32_t sref_va, r0_off, orig_sky_h, orig_sky_io, orig_sky_va, orig_sky_foff;
	uint32_t orig_mod_h, orig_mod_io, orig_mod_va, orig_mod_foff;
	uint32_t orig_ag_h, orig_ag_va, orig_ag_foff;
	int32_t old_n, old_m, old_s, old_p, old_a, old_sa_cnt, old_sl_cnt, old_g_cnt, i;
	uint32_t old_n_va, old_m_va, old_s_va, old_g_va, old_g0_foff, old_p_va;
	uint32_t old_checksum, new_checksum;
	int add_moon;
	struct dn_mesh_part moon_part;
	uint32_t moon_vrel = 0u, moon_irel = 0u;
	uint32_t new_m_foff, new_n_foff, new_mk_foff, new_mi_foff, new_g_foff, new_p_foff, new_s_foff;
	uint32_t ag_foff, an_foff, a_foff, fd_foff;
	uint32_t sky_foff, sa_foff, sl_foff;
	int32_t kmod_idx, kantr_idx, ksky_idx;
	uint32_t h = 0xFFFFFFFFu, na = 0u;

	if (scnr_foff + sizeof(struct scenario) > out->size)
		return 0;
	sref_cnt = (int32_t)dn_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, sky_references));
	sref_va = dn_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, sky_references) + 4u);
	if (sref_cnt <= 0 || sref_va < tag_base)
		return 0;
	r0_off = toff + (sref_va - tag_base);
	if (r0_off + 16u > out->size)
		return 0;
	orig_sky_h = dn_r32(out->data + r0_off + 0x0Cu);
	if (orig_sky_h == 0xFFFFFFFFu)
		return 0;
	orig_sky_io = toff + 0x28u + (orig_sky_h & 0xFFFFu) * 32u;
	if (orig_sky_io + 32u > out->size)
		return 0;
	orig_sky_va = dn_r32(out->data + orig_sky_io + 0x14u);
	if (orig_sky_va < tag_base)
		return 0;
	orig_sky_foff = toff + (orig_sky_va - tag_base);
	if (orig_sky_foff + 0xD0u > out->size)
		return 0;

	orig_mod_h = dn_r32(out->data + orig_sky_foff + 0x0Cu);
	if (orig_mod_h == 0xFFFFFFFFu)
		return 0;
	orig_mod_io = toff + 0x28u + (orig_mod_h & 0xFFFFu) * 32u;
	if (orig_mod_io + 32u > out->size)
		return 0;
	orig_mod_va = dn_r32(out->data + orig_mod_io + 0x14u);
	if (orig_mod_va < tag_base)
		return 0;
	orig_mod_foff = toff + (orig_mod_va - tag_base);
	if (orig_mod_foff + 0xE8u > out->size)
		return 0;

	old_checksum = dn_r32(out->data + orig_mod_foff + 0x04u);
	new_checksum = old_checksum ^ 0x0F0F5123u;
	old_m = (int32_t)dn_r32(out->data + orig_mod_foff + 0xACu);
	old_m_va = dn_r32(out->data + orig_mod_foff + 0xB0u);
	old_n = (int32_t)dn_r32(out->data + orig_mod_foff + 0xB8u);
	old_n_va = dn_r32(out->data + orig_mod_foff + 0xBCu);
	old_g_cnt = (int32_t)dn_r32(out->data + orig_mod_foff + 0xD0u);
	old_g_va = dn_r32(out->data + orig_mod_foff + 0xD4u);
	old_s = (int32_t)dn_r32(out->data + orig_mod_foff + 0xDCu);
	old_s_va = dn_r32(out->data + orig_mod_foff + 0xE0u);

	if (old_n <= 0 || old_n >= 63 || old_n_va < tag_base || old_g_cnt <= 0 || old_g_va < tag_base)
		return 0;
	old_g0_foff = toff + (old_g_va - tag_base);
	if (old_g0_foff + 0x30u > out->size)
		return 0;
	old_p = (int32_t)dn_r32(out->data + old_g0_foff + 0x24u);
	old_p_va = dn_r32(out->data + old_g0_foff + 0x28u);
	if (old_p < 0 || old_p >= 31 || (old_p > 0 && old_p_va < tag_base))
		return 0;

	add_moon = (dn->sky_extras <= OF_DN_EXTRAS_NO_CLOUDS && moon_shdr_idx >= 0) ? 1 : 0;
	memset(&moon_part, 0, sizeof(moon_part));
	if (add_moon)
	{
		float orig_min_r = 0.0f;
		float moon_r = 12000.0f;
		float moon_half;
		uint32_t voff = dn_r32(out->data + toff + 0x14u);
		int32_t pi;
		for (pi = 0; pi < old_p; pi++)
		{
			uint32_t pf = toff + (old_p_va - tag_base) + (uint32_t)pi * 0x84u;
			uint16_t vtype;
			uint32_t vcnt, vrel, stride = 0u, scan_cnt, vi;
			if (pf + 0x84u > out->size)
				break;
			vtype = (uint16_t)(out->data[pf + 0x54u] | (out->data[pf + 0x55u] << 8));
			vcnt = dn_r32(out->data + pf + 0x58u);
			vrel = dn_r32(out->data + pf + 0x64u);
			if (vtype == 4u)
				stride = 68u;
			else if (vtype == 5u)
				stride = 32u;
			else
				continue;
			scan_cnt = (vcnt > 256u) ? 256u : vcnt;
			for (vi = 0u; vi < scan_cnt; vi++)
			{
				uint32_t vo = voff + vrel + vi * stride;
				float vx, vy, vz, vr;
				if (vo + 12u > out->size)
					break;
				memcpy(&vx, out->data + vo + 0u, 4u);
				memcpy(&vy, out->data + vo + 4u, 4u);
				memcpy(&vz, out->data + vo + 8u, 4u);
				vr = (float)sqrt((double)(vx * vx + vy * vy + vz * vz));
				if (vr >= 100.0f && (orig_min_r == 0.0f || vr < orig_min_r))
					orig_min_r = vr;
			}
		}
		if (orig_min_r >= 100.0f)
			moon_r = dn_clampf(orig_min_r * 0.78f, 3000.0f, 82000.0f);
		moon_half = moon_r * (11000.0f / 86000.0f);
		if (!dn_build_billboard_part(&moon_part, -moon_r, 0.0f, 0.0f, moon_half, old_s, old_n))
			add_moon = 0;
		else
		{
			float orig_u_scl = 1.0f, orig_v_scl = 1.0f;
			int vi;
			memcpy(&orig_u_scl, out->data + orig_mod_foff + 0x30u, 4u);
			memcpy(&orig_v_scl, out->data + orig_mod_foff + 0x34u, 4u);
			if (orig_u_scl <= 0.0001f && orig_u_scl >= -0.0001f) orig_u_scl = 1.0f;
			if (orig_v_scl <= 0.0001f && orig_v_scl >= -0.0001f) orig_v_scl = 1.0f;
			for (vi = 0; vi < moon_part.vertex_count; vi++)
			{
				uint8_t *vp = moon_part.verts + (size_t)vi * 68u;
				float uv[2];
				memcpy(uv, vp + 0x30u, 8u);
				uv[0] /= orig_u_scl;
				uv[1] /= orig_v_scl;
				memcpy(vp + 0x30u, uv, 8u);
			}
			if (!openforge_cb_splice_model_raw(
					out, io_tag_data_offset,
					moon_part.verts, (uint32_t)moon_part.vertex_count * 68u,
					moon_part.indices, (uint32_t)moon_part.index_count * 2u,
					&moon_vrel, &moon_irel))
			{
				dn_free_part(&moon_part);
				add_moon = 0;
			}
		}
	}

	/* Refresh file offsets after potential splice/realloc */
	toff = *io_tag_data_offset;
	tag_base = openforge_cb_active_tag_base();
	scnr_foff = toff + scnr_off;
	orig_sky_foff = toff + (orig_sky_va - tag_base);
	orig_mod_foff = toff + (orig_mod_va - tag_base);
	old_g0_foff = toff + (old_g_va - tag_base);

	/* 1. Clone stock sky 'mod2' + append sun_orbit node, sun_orbit_mkr, optional moon shader & part */
	new_m_foff = openforge_cb_buf_alloc(out, 0xE8u, 4u);
	new_n_foff = openforge_cb_buf_alloc(out, (uint32_t)(old_n + 1) * 0x9Cu, 4u);
	new_mk_foff = openforge_cb_buf_alloc(out, (uint32_t)(old_m + 1) * 0x40u, 4u);
	new_mi_foff = openforge_cb_buf_alloc(out, 0x20u, 4u);
	new_g_foff = openforge_cb_buf_alloc(out, (uint32_t)old_g_cnt * 0x30u, 4u);
	new_p_foff = openforge_cb_buf_alloc(out, (uint32_t)(old_p + add_moon) * 0x84u, 4u);
	new_s_foff = openforge_cb_buf_alloc(out, (uint32_t)(old_s + add_moon) * 0x20u, 4u);
	if (!new_m_foff || !new_n_foff || !new_mk_foff || !new_mi_foff || !new_g_foff || !new_p_foff || !new_s_foff)
	{
		dn_free_part(&moon_part);
		return 0;
	}

	/* Re-fetch source pointers in case buf_alloc realloc'd out->data */
	orig_mod_foff = toff + (orig_mod_va - tag_base);
	old_g0_foff = toff + (old_g_va - tag_base);
	memcpy(out->data + new_m_foff, out->data + orig_mod_foff, 0xE8u);
	memset(out->data + new_n_foff, 0, (size_t)(old_n + 1) * 0x9Cu);
	memset(out->data + new_mk_foff, 0, (size_t)(old_m + 1) * 0x40u);
	memset(out->data + new_mi_foff, 0, 0x20u);
	memcpy(out->data + new_g_foff, out->data + old_g0_foff, (size_t)old_g_cnt * 0x30u);
	memset(out->data + new_p_foff, 0, (size_t)(old_p + add_moon) * 0x84u);
	memset(out->data + new_s_foff, 0, (size_t)(old_s + add_moon) * 0x20u);

	memcpy(out->data + new_n_foff, out->data + toff + (old_n_va - tag_base), (size_t)old_n * 0x9Cu);
	{
		uint32_t sn = new_n_foff + (uint32_t)old_n * 0x9Cu;
		uint16_t orig_child = (uint16_t)(out->data[new_n_foff + 0x22u] | (out->data[new_n_foff + 0x23u] << 8));
		snprintf((char *)out->data + sn, 32, "sun_orbit");
		dn_w16(out->data + sn + 0x20u, orig_child);
		dn_w16(out->data + sn + 0x22u, 0xFFFFu);
		dn_w16(out->data + sn + 0x24u, 0u);
		dn_wf32(out->data + sn + 0x40u, 1.0f);
		dn_write_ce_node_identity_inv(out->data + sn);
		dn_w16(out->data + new_n_foff + 0x22u, (uint16_t)old_n);
	}

	if (old_m > 0 && old_m_va >= tag_base)
		memcpy(out->data + new_mk_foff, out->data + toff + (old_m_va - tag_base), (size_t)old_m * 0x40u);
	{
		uint32_t mk = new_mk_foff + (uint32_t)old_m * 0x40u;
		snprintf((char *)out->data + mk, 32, "sun_orbit_mkr");
		dn_w32(out->data + mk + 0x34u, 1u);
		dn_w32(out->data + mk + 0x38u, tag_base + (new_mi_foff - toff));
		out->data[new_mi_foff + 0x02u] = (uint8_t)old_n;
		dn_wf32(out->data + new_mi_foff + 0x04u, 86000.0f);
		dn_wf32(out->data + new_mi_foff + 0x1Cu, 1.0f);
		dn_sort_ce_model_markers(out->data + new_mk_foff, old_m + 1);
	}

	if (old_s > 0 && old_s_va >= tag_base)
		memcpy(out->data + new_s_foff, out->data + toff + (old_s_va - tag_base), (size_t)old_s * 0x20u);
	if (add_moon)
		dn_write_ce_tagref(out, toff, new_s_foff + (uint32_t)old_s * 0x20u, 'schi', moon_shdr_idx);

	if (old_p > 0)
		memcpy(out->data + new_p_foff, out->data + toff + (old_p_va - tag_base), (size_t)old_p * 0x84u);
	if (add_moon)
	{
		uint32_t pf = new_p_foff + (uint32_t)old_p * 0x84u;
		dn_w16(out->data + pf + 0x04u, (uint16_t)old_s);
		out->data[pf + 0x06u] = (uint8_t)(old_p > 0 ? old_p - 1 : 0xFF);
		out->data[pf + 0x07u] = 0xFFu;
		dn_w16(out->data + pf + 0x08u, (uint16_t)old_n);
		dn_w16(out->data + pf + 0x0Au, 0u);
		dn_wf32(out->data + pf + 0x0Cu, 1.0f);
		dn_w16(out->data + pf + 0x44u, 1u);
		dn_w32(out->data + pf + 0x48u, (uint32_t)(moon_part.index_count - 2));
		dn_w32(out->data + pf + 0x4Cu, moon_irel);
		dn_w16(out->data + pf + 0x54u, 4u);
		dn_w32(out->data + pf + 0x58u, (uint32_t)moon_part.vertex_count);
		dn_w32(out->data + pf + 0x64u, moon_vrel);
		if (old_p > 0)
			out->data[new_p_foff + (uint32_t)(old_p - 1) * 0x84u + 0x07u] = (uint8_t)old_p;
		dn_free_part(&moon_part);
	}

	dn_w32(out->data + new_g_foff + 0x24u, (uint32_t)(old_p + add_moon));
	dn_w32(out->data + new_g_foff + 0x28u, tag_base + (new_p_foff - toff));

	dn_w32(out->data + new_m_foff + 0x04u, new_checksum);
	dn_w32(out->data + new_m_foff + 0xACu, (uint32_t)(old_m + 1));
	dn_w32(out->data + new_m_foff + 0xB0u, tag_base + (new_mk_foff - toff));
	dn_w32(out->data + new_m_foff + 0xB8u, (uint32_t)(old_n + 1));
	dn_w32(out->data + new_m_foff + 0xBCu, tag_base + (new_n_foff - toff));
	dn_w32(out->data + new_m_foff + 0xD0u, (uint32_t)old_g_cnt);
	dn_w32(out->data + new_m_foff + 0xD4u, tag_base + (new_g_foff - toff));
	dn_w32(out->data + new_m_foff + 0xDCu, (uint32_t)(old_s + add_moon));
	dn_w32(out->data + new_m_foff + 0xE0u, tag_base + (new_s_foff - toff));

	kmod_idx = openforge_cb_alloc_custom_tag(out, toff, scnr_off, 'mod2', 0xFFFFFFFFu, 0xFFFFFFFFu, DN_KEEP_SKY_MOD_PATH, new_m_foff, &h, &na);
	if (kmod_idx < 0)
		return 0;

	/* 2. Clone/create matching (old_n + 1)-node 'antr' tag */
	orig_sky_foff = toff + (orig_sky_va - tag_base);
	orig_ag_h = dn_r32(out->data + orig_sky_foff + 0x1Cu);
	orig_ag_va = 0u;
	orig_ag_foff = 0u;
	old_a = 0;
	if (orig_ag_h != 0xFFFFFFFFu)
	{
		uint32_t ag_io = toff + 0x28u + (orig_ag_h & 0xFFFFu) * 32u;
		if (ag_io + 32u <= out->size)
		{
			orig_ag_va = dn_r32(out->data + ag_io + 0x14u);
			if (orig_ag_va >= tag_base)
			{
				orig_ag_foff = toff + (orig_ag_va - tag_base);
				if (orig_ag_foff + 0x80u <= out->size)
					old_a = (int32_t)dn_r32(out->data + orig_ag_foff + 0x74u);
			}
		}
	}
	if (old_a < 0) old_a = 0;

	ag_foff = openforge_cb_buf_alloc(out, 0x80u, 4u);
	an_foff = openforge_cb_buf_alloc(out, (uint32_t)(old_n + 1) * 0x40u, 4u);
	a_foff = openforge_cb_buf_alloc(out, (uint32_t)(old_a + 1) * 0xB4u, 4u);
	fd_foff = openforge_cb_buf_alloc(out, (uint32_t)OF_DN_ANIM_FRAMES * 8u, 4u);
	if (!ag_foff || !an_foff || !a_foff || !fd_foff)
		return 0;

	memset(out->data + ag_foff, 0, 0x80u);
	memset(out->data + an_foff, 0, (size_t)(old_n + 1) * 0x40u);
	memset(out->data + a_foff, 0, (size_t)(old_a + 1) * 0xB4u);
	if (orig_ag_foff)
	{
		orig_ag_foff = toff + (orig_ag_va - tag_base);
		memcpy(out->data + ag_foff, out->data + orig_ag_foff, 0x80u);
		if (old_a > 0)
		{
			uint32_t old_a_va = dn_r32(out->data + orig_ag_foff + 0x78u);
			if (old_a_va >= tag_base)
			{
				memcpy(out->data + a_foff, out->data + toff + (old_a_va - tag_base), (size_t)old_a * 0xB4u);
				for (i = 0; i < old_a; i++)
				{
					uint32_t ao = a_foff + (uint32_t)i * 0xB4u;
					dn_w32(out->data + ao + 0x28u, new_checksum);
					dn_w16(out->data + ao + 0x2Cu, (uint16_t)(old_n + 1));
				}
			}
		}
	}
	for (i = 0; i < old_n + 1; i++)
	{
		uint32_t src_nd = new_n_foff + (uint32_t)i * 0x9Cu;
		uint32_t dst_an = an_foff + (uint32_t)i * 0x40u;
		memcpy(out->data + dst_an, out->data + src_nd, 32u);
		memcpy(out->data + dst_an + 0x20u, out->data + src_nd + 0x20u, 6u);
	}
	dn_build_rig_antr_frames(dn, OF_DN_ANIM_FRAMES, out->data + fd_foff);
	{
		uint32_t oa = a_foff + (uint32_t)old_a * 0xB4u;
		snprintf((char *)out->data + oa, 32, "sun_orbit");
		dn_w16(out->data + oa + 0x20u, 1u);
		dn_w16(out->data + oa + 0x22u, OF_DN_ANIM_FRAMES);
		dn_w16(out->data + oa + 0x24u, 8u);
		dn_w32(out->data + oa + 0x28u, new_checksum);
		dn_w16(out->data + oa + 0x2Cu, (uint16_t)(old_n + 1));
		dn_w16(out->data + oa + 0x38u, 0xFFFFu);
		dn_w16(out->data + oa + 0x3Cu, 0xFFFFu);
		dn_w16(out->data + oa + 0x42u, 0xFFFFu);
		dn_w32(out->data + oa + 0x6Cu + (uint32_t)(old_n >> 5) * 4u, 1u << (old_n & 31));
		dn_w32(out->data + oa + 0xA0u, (uint32_t)(OF_DN_ANIM_FRAMES * 8u));
		dn_w32(out->data + oa + 0xACu, tag_base + (fd_foff - toff));
	}
	dn_w32(out->data + ag_foff + 0x68u, (uint32_t)(old_n + 1));
	dn_w32(out->data + ag_foff + 0x6Cu, tag_base + (an_foff - toff));
	dn_w32(out->data + ag_foff + 0x74u, (uint32_t)(old_a + 1));
	dn_w32(out->data + ag_foff + 0x78u, tag_base + (a_foff - toff));

	kantr_idx = openforge_cb_alloc_custom_tag(out, toff, scnr_off, 'antr', 0xFFFFFFFFu, 0xFFFFFFFFu, DN_KEEP_SKY_ANTR_PATH, ag_foff, &h, &na);
	if (kantr_idx < 0)
		return 0;

	/* 3. Clone stock 'sky ' tag, append orbit anim, point lights[0].marker_name to sun_orbit_mkr */
	orig_sky_foff = toff + (orig_sky_va - tag_base);
	old_sa_cnt = (int32_t)dn_r32(out->data + orig_sky_foff + 0xB8u);
	old_sl_cnt = (int32_t)dn_r32(out->data + orig_sky_foff + 0xC4u);
	if (old_sa_cnt < 0) old_sa_cnt = 0;
	if (old_sl_cnt < 0) old_sl_cnt = 0;

	sky_foff = openforge_cb_buf_alloc(out, 0xD0u, 4u);
	sa_foff = openforge_cb_buf_alloc(out, (uint32_t)(old_sa_cnt + 1) * 0x24u, 4u);
	sl_foff = (old_sl_cnt > 0) ? openforge_cb_buf_alloc(out, (uint32_t)old_sl_cnt * 0x74u, 4u) : 0u;
	if (!sky_foff || !sa_foff || (old_sl_cnt > 0 && !sl_foff))
		return 0;

	orig_sky_foff = toff + (orig_sky_va - tag_base);
	memcpy(out->data + sky_foff, out->data + orig_sky_foff, 0xD0u);
	memset(out->data + sa_foff, 0, (size_t)(old_sa_cnt + 1) * 0x24u);
	if (old_sa_cnt > 0)
	{
		uint32_t osa_va = dn_r32(out->data + orig_sky_foff + 0xBCu);
		if (osa_va >= tag_base)
			memcpy(out->data + sa_foff, out->data + toff + (osa_va - tag_base), (size_t)old_sa_cnt * 0x24u);
	}
	dn_w16(out->data + sa_foff + (uint32_t)old_sa_cnt * 0x24u + 0x00u, (uint16_t)old_a);
	dn_wf32(out->data + sa_foff + (uint32_t)old_sa_cnt * 0x24u + 0x04u, dn->cycle_period_sec);
	dn_w32(out->data + sky_foff + 0xB8u, (uint32_t)(old_sa_cnt + 1));
	dn_w32(out->data + sky_foff + 0xBCu, tag_base + (sa_foff - toff));

	if (old_sl_cnt > 0)
	{
		uint32_t osl_va = dn_r32(out->data + orig_sky_foff + 0xC8u);
		if (osl_va >= tag_base)
			memcpy(out->data + sl_foff, out->data + toff + (osl_va - tag_base), (size_t)old_sl_cnt * 0x74u);
		memset(out->data + sl_foff + 0x10u, 0, 32u);
		snprintf((char *)out->data + sl_foff + 0x10u, 32, "sun_orbit_mkr");
		if (dn->lighting_style == OF_DN_LIGHT_DARK_SUN_MOON)
		{
			for (i = 0; i < old_sl_cnt; i++)
			{
				uint32_t slo = sl_foff + (uint32_t)i * 0x74u;
				dn_w32(out->data + slo + 0x4Cu, dn_r32(out->data + slo + 0x4Cu) & ~1u);
				dn_wf32(out->data + slo + 0x5Cu, 0.0f);
			}
		}
		dn_w32(out->data + sky_foff + 0xC4u, (uint32_t)old_sl_cnt);
		dn_w32(out->data + sky_foff + 0xC8u, tag_base + (sl_foff - toff));
	}

	dn_write_ce_tagref(out, toff, sky_foff + 0x00u, 'mod2', kmod_idx);
	dn_write_ce_tagref(out, toff, sky_foff + 0x10u, 'antr', kantr_idx);

	ksky_idx = openforge_cb_alloc_custom_tag(out, toff, scnr_off, 'sky ', 0xFFFFFFFFu, 0xFFFFFFFFu, DN_KEEP_SKY_TAG_PATH, sky_foff, &h, &na);
	if (ksky_idx < 0)
		return 0;

	{
		int32_t si;
		for (si = 0; si < sref_cnt; si++)
			dn_write_ce_tagref(out, toff, toff + (sref_va - tag_base) + (uint32_t)si * 16u, 'sky ', ksky_idx);
	}
	return 1;
}

static void dn_eval_ce_model_node_matrices(
	struct forge_byte_buf const *out,
	uint32_t toff,
	uint32_t nodes_foff,
	int node_cnt,
	real_matrix4x3 *out_mats)
{
	real_matrix4x3 locals[MAXIMUM_NODES_PER_ANIMATION];
	int16_t parents[MAXIMUM_NODES_PER_ANIMATION];
	int done[MAXIMUM_NODES_PER_ANIMATION];
	int i, pass;

	for (i = 0; i < node_cnt; i++)
	{
		uint32_t nf = nodes_foff + (uint32_t)i * 0x9Cu;
		float t[3], q[4];
		if (nf + 0x9Cu > out->size)
		{
			dn_set_identity_matrix4x3(&locals[i]);
			parents[i] = -1;
			done[i] = 1;
			out_mats[i] = locals[i];
			continue;
		}
		parents[i] = (int16_t)(out->data[nf + 0x24u] | (out->data[nf + 0x25u] << 8));
		memcpy(t, out->data + nf + 0x28u, 12u);
		memcpy(q, out->data + nf + 0x34u, 16u);
		dn_mat4x3_from_halo_quat(q, t, &locals[i]);
		if (parents[i] < 0 || parents[i] >= node_cnt)
		{
			out_mats[i] = locals[i];
			done[i] = 1;
		}
		else
		{
			dn_set_identity_matrix4x3(&out_mats[i]);
			done[i] = 0;
		}
	}
	(void)toff;
	for (pass = 0; pass < node_cnt; pass++)
	{
		int progressed = 0;
		for (i = 0; i < node_cnt; i++)
		{
			if (!done[i] && done[parents[i]])
			{
				dn_mat4x3_mul(&out_mats[parents[i]], &locals[i], &out_mats[i]);
				done[i] = 1;
				progressed = 1;
			}
		}
		if (!progressed)
			break;
	}
}

static int32_t dn_wrap_ce_sky_shader(
	struct forge_byte_buf *out,
	uint32_t toff,
	uint32_t scnr_off,
	int32_t orig_idx,
	uint32_t orig_grp,
	int role,
	int32_t mask_idx,
	float slide_period,
	float start_phase_sec,
	int wrap_serial,
	uint32_t *out_grp)
{
	uint32_t tag_base = openforge_cb_active_tag_base();
	int32_t tcnt;
	uint32_t sio, sva, sfoff;

	if (out_grp) *out_grp = orig_grp;
	if (orig_idx < 0 || toff + 0x28u > out->size)
		return orig_idx;
	tcnt = (int32_t)dn_r32(out->data + toff + 0x0Cu);
	if (orig_idx >= tcnt)
		return orig_idx;
	sio = toff + 0x28u + (uint32_t)orig_idx * 32u;
	sva = dn_r32(out->data + sio + 0x14u);
	if (sva < tag_base)
		return orig_idx;
	sfoff = toff + (sva - tag_base);

	if (role == 0 && (orig_grp == 'soso' || orig_grp == 'senv'))
		return orig_idx;

	if ((orig_grp == 'schi' || orig_grp == 'scex') && sfoff + 0x6Cu <= out->size)
	{
		uint8_t src_def[0x6C];
		uint8_t src_maps[3 * 0xDC];
		uint32_t mb_off = 0x54u;
		int32_t orig_cnt, copy_cnt;
		uint32_t mva, mfoff, def_foff, maps_foff, h = 0xFFFFFFFFu, na = 0u;
		int blend_fn;
		float row_v;
		char name[96];

		memcpy(src_def, out->data + sfoff, 0x6Cu);
		blend_fn = (int)(src_def[0x2Cu] | (src_def[0x2Du] << 8));
		/* Energy-preserving cross-fade: alpha-blended night layers stay at full opacity behind day sky */
		if (role == 0 && blend_fn != 3 && blend_fn != 4)
			return orig_idx;
		orig_cnt = (int32_t)dn_r32(src_def + 0x54u);
		mva = dn_r32(src_def + 0x58u);
		if (orig_grp == 'scex')
		{
			int32_t cnt2 = (int32_t)dn_r32(src_def + 0x60u);
			uint32_t va2 = dn_r32(src_def + 0x64u);
			if (orig_cnt <= 0 || (orig_cnt >= 4 && cnt2 > 0 && cnt2 <= 3))
			{
				mb_off = 0x60u;
				orig_cnt = cnt2;
				mva = va2;
			}
		}
		if (orig_cnt <= 0 || mva < tag_base)
			return orig_idx;
		if (role == 0 && orig_cnt >= 4)
			return orig_idx;
		copy_cnt = (orig_cnt > 3) ? 3 : orig_cnt;
		mfoff = toff + (mva - tag_base);
		if (mfoff + (uint32_t)copy_cnt * 0xDCu > out->size)
			return orig_idx;
		memcpy(src_maps, out->data + mfoff, (size_t)copy_cnt * 0xDCu);

		row_v = (role == 0) ? 0.6875f : ((blend_fn == 3 || blend_fn == 4) ? 0.8125f : 0.5625f);
		def_foff = openforge_cb_buf_alloc(out, 0x6Cu, 4u);
		maps_foff = openforge_cb_buf_alloc(out, (uint32_t)(copy_cnt + 1) * 0xDCu, 4u);
		if (!def_foff || !maps_foff)
			return orig_idx;
		memcpy(out->data + def_foff, src_def, 0x6Cu);
		out->data[def_foff + 0x29u] |= 0x04u;
		dn_w16(out->data + def_foff + 0x24u, 6u);
		dn_w32(out->data + def_foff + 0x38u, 0xFFFFFFFFu);
		/* Clear extra_layers so an unwrapped shader cannot bleed through at night */
		dn_w32(out->data + def_foff + 0x48u, 0u);
		dn_w32(out->data + def_foff + 0x4Cu, 0u);
		dn_w32(out->data + def_foff + 0x50u, 0u);
		dn_w32(out->data + def_foff + 0x54u, (uint32_t)(copy_cnt + 1));
		dn_w32(out->data + def_foff + 0x58u, tag_base + (maps_foff - toff));
		dn_w32(out->data + def_foff + 0x60u, 0u);
		dn_w32(out->data + def_foff + 0x64u, 0u);
		dn_w32(out->data + def_foff + 0x68u, 0u);
		memcpy(out->data + maps_foff, src_maps, (size_t)copy_cnt * 0xDCu);
		{
			uint16_t mask_afn = 2u;
			if (role == 1 && blend_fn == 0 && copy_cnt >= 2)
			{
				int mi, all_curr = 1;
				for (mi = 0; mi < copy_cnt - 1; mi++)
				{
					uint16_t a = (uint16_t)(out->data[maps_foff + (uint32_t)mi * 0xDCu + 0x2Eu] |
						(out->data[maps_foff + (uint32_t)mi * 0xDCu + 0x2Fu] << 8));
					if (a != 0u) { all_curr = 0; break; }
				}
				if (all_curr)
					mask_afn = 1u;
			}
			dn_w16(out->data + maps_foff + (uint32_t)(copy_cnt - 1) * 0xDCu + 0x2Cu, 2u);
			dn_w16(out->data + maps_foff + (uint32_t)(copy_cnt - 1) * 0xDCu + 0x2Eu, mask_afn);
		}
		dn_fill_tod_mask_stage(out->data + maps_foff + (uint32_t)copy_cnt * 0xDCu, row_v, slide_period, start_phase_sec);
		dn_write_ce_tagref(out, toff, maps_foff + (uint32_t)copy_cnt * 0xDCu + 0x6Cu, 'bitm', mask_idx);
		if (out_grp) *out_grp = 'schi';
		snprintf(name, sizeof(name), "openforge\\day_night\\dual_shdr_%02d", wrap_serial);
		return openforge_cb_alloc_custom_tag(out, toff, scnr_off, 'schi', 'shdr', 0xFFFFFFFFu, name, def_foff, &h, &na);
	}

	if (role == 0 && orig_grp == 'sotr' && sfoff + 0x5Cu <= out->size)
	{
		int32_t mc = (int32_t)dn_r32(out->data + sfoff + 0x54u);
		uint32_t mva = dn_r32(out->data + sfoff + 0x58u);
		int blend_fn = (int)(out->data[sfoff + 0x2Cu] | (out->data[sfoff + 0x2Du] << 8));
		uint8_t src_maps[2 * 0x64];
		int src_cnt, add_mask, dst_cnt, mi;
		uint32_t mfoff, def_foff, maps_foff, h = 0xFFFFFFFFu, na = 0u;
		char name[96];

		if (mc <= 0 || mva < tag_base)
			return orig_idx;
		src_cnt = (mc > 2) ? 2 : (int)mc;
		mfoff = toff + (mva - tag_base);
		if (mfoff + (uint32_t)src_cnt * 0x64u > out->size)
			return orig_idx;
		memcpy(src_maps, out->data + mfoff, (size_t)src_cnt * 0x64u);
		add_mask = (blend_fn == 3 || blend_fn == 4) ? 1 : 0;
		dst_cnt = src_cnt + add_mask;

		def_foff = openforge_cb_buf_alloc(out, 0x6Cu, 4u);
		maps_foff = openforge_cb_buf_alloc(out, (uint32_t)dst_cnt * 0xDCu, 4u);
		if (!def_foff || !maps_foff)
			return orig_idx;
		memset(out->data + def_foff, 0, 0x6Cu);
		memset(out->data + maps_foff, 0, (size_t)dst_cnt * 0xDCu);
		openforge_cb_init_schema_null_refs(out, toff, 'schi', def_foff);
		dn_w16(out->data + def_foff + 0x24u, 6u);
		out->data[def_foff + 0x29u] = 0x04u;
		dn_w16(out->data + def_foff + 0x2Cu, (uint16_t)blend_fn);
		dn_w32(out->data + def_foff + 0x38u, 0xFFFFFFFFu);
		dn_w32(out->data + def_foff + 0x54u, (uint32_t)dst_cnt);
		dn_w32(out->data + def_foff + 0x58u, tag_base + (maps_foff - toff));

		for (mi = 0; mi < src_cnt; mi++)
		{
			uint8_t const *sm = src_maps + (size_t)mi * 0x64u;
			uint32_t dm = maps_foff + (uint32_t)mi * 0xDCu;
			float u_scale = 1.0f, v_scale = 1.0f;
			uint32_t bh = dn_r32(sm + 0x28u);
			int32_t base_bitm = (bh != 0xFFFFFFFFu) ? (int32_t)(bh & 0xFFFFu) : -1;
			memcpy(&u_scale, sm + 0x04u, 4u);
			memcpy(&v_scale, sm + 0x08u, 4u);
			if (u_scale <= 0.0001f && u_scale >= -0.0001f) u_scale = 1.0f;
			if (v_scale <= 0.0001f && v_scale >= -0.0001f) v_scale = 1.0f;
			if (mi < src_cnt - 1)
			{
				dn_w16(out->data + dm + 0x2Cu, 2u); /* multiply */
				dn_w16(out->data + dm + 0x2Eu, 0u);
			}
			else if (add_mask)
			{
				dn_w16(out->data + dm + 0x2Cu, 2u);
				dn_w16(out->data + dm + 0x2Eu, 2u);
			}
			dn_wf32(out->data + dm + 0x54u, u_scale);
			dn_wf32(out->data + dm + 0x58u, v_scale);
			if (base_bitm >= 0 && base_bitm < tcnt)
				dn_write_ce_tagref(out, toff, dm + 0x6Cu, 'bitm', base_bitm);
			else
				dn_w32(out->data + dm + 0x6Cu + 0x0Cu, 0xFFFFFFFFu);
			memcpy(out->data + dm + 0xA4u, sm + 0x2Cu, 0x38u);
		}
		if (add_mask)
		{
			uint32_t m1 = maps_foff + (uint32_t)src_cnt * 0xDCu;
			dn_fill_tod_mask_stage(out->data + m1, 0.6875f, slide_period, start_phase_sec);
			dn_write_ce_tagref(out, toff, m1 + 0x6Cu, 'bitm', mask_idx);
		}
		if (out_grp) *out_grp = 'schi';
		snprintf(name, sizeof(name), "openforge\\day_night\\dual_shdr_%02d", wrap_serial);
		return openforge_cb_alloc_custom_tag(out, toff, scnr_off, 'schi', 'shdr', 0xFFFFFFFFu, name, def_foff, &h, &na);
	}

	if (role == 1 && (orig_grp == 'soso' || orig_grp == 'senv' || orig_grp == 'sotr'))
	{
		uint32_t bh = 0xFFFFFFFFu;
		int32_t base_bitm = -1;
		float u_scale = 1.0f, v_scale = 1.0f;
		int blend_fn = 0;
		uint8_t tex_anim[0x38];
		uint32_t def_foff, maps_foff, h = 0xFFFFFFFFu, na = 0u;
		float row_v;
		char name[96];
		memset(tex_anim, 0, sizeof(tex_anim));

		if (orig_grp == 'soso' && sfoff + 0x134u <= out->size)
		{
			memcpy(&u_scale, out->data + sfoff + 0x9Cu, 4u);
			memcpy(&v_scale, out->data + sfoff + 0xA0u, 4u);
			bh = dn_r32(out->data + sfoff + 0xB0u);
			memcpy(tex_anim, out->data + sfoff + 0xFCu, 0x38u);
		}
		else if (orig_grp == 'senv' && sfoff + 0x98u <= out->size)
		{
			bh = dn_r32(out->data + sfoff + 0x94u);
		}
		else if (orig_grp == 'sotr' && sfoff + 0x5Cu <= out->size)
		{
			int32_t mc = (int32_t)dn_r32(out->data + sfoff + 0x54u);
			uint32_t mva = dn_r32(out->data + sfoff + 0x58u);
			blend_fn = (int)(out->data[sfoff + 0x2Cu] | (out->data[sfoff + 0x2Du] << 8));
			if (mc > 0 && mva >= tag_base)
			{
				uint32_t mf = toff + (mva - tag_base);
				if (mf + 0x64u <= out->size)
				{
					memcpy(&u_scale, out->data + mf + 0x04u, 4u);
					memcpy(&v_scale, out->data + mf + 0x08u, 4u);
					bh = dn_r32(out->data + mf + 0x28u);
					memcpy(tex_anim, out->data + mf + 0x2Cu, 0x38u);
				}
			}
		}
		if (bh == 0xFFFFFFFFu)
			return orig_idx;
		base_bitm = (int32_t)(bh & 0xFFFFu);
		if (base_bitm < 0 || base_bitm >= tcnt)
			return orig_idx;
		if (u_scale <= 0.0001f && u_scale >= -0.0001f) u_scale = 1.0f;
		if (v_scale <= 0.0001f && v_scale >= -0.0001f) v_scale = 1.0f;
		row_v = (blend_fn == 3 || blend_fn == 4) ? 0.8125f : 0.5625f;

		def_foff = openforge_cb_buf_alloc(out, 0x6Cu, 4u);
		maps_foff = openforge_cb_buf_alloc(out, 2u * 0xDCu, 4u);
		if (!def_foff || !maps_foff)
			return orig_idx;
		memset(out->data + def_foff, 0, 0x6Cu);
		memset(out->data + maps_foff, 0, 2u * 0xDCu);
		openforge_cb_init_schema_null_refs(out, toff, 'schi', def_foff);
		dn_w16(out->data + def_foff + 0x24u, 6u);
		out->data[def_foff + 0x29u] = 0x04u;
		dn_w16(out->data + def_foff + 0x2Cu, (uint16_t)blend_fn);
		dn_w32(out->data + def_foff + 0x38u, 0xFFFFFFFFu);
		dn_w32(out->data + def_foff + 0x54u, 2u);
		dn_w32(out->data + def_foff + 0x58u, tag_base + (maps_foff - toff));

		dn_w16(out->data + maps_foff + 0x2Cu, 2u);
		dn_w16(out->data + maps_foff + 0x2Eu, (orig_grp == 'sotr') ? 2u : 1u);
		dn_wf32(out->data + maps_foff + 0x54u, u_scale);
		dn_wf32(out->data + maps_foff + 0x58u, v_scale);
		dn_write_ce_tagref(out, toff, maps_foff + 0x6Cu, 'bitm', base_bitm);
		memcpy(out->data + maps_foff + 0xA4u, tex_anim, 0x38u);
		dn_fill_tod_mask_stage(out->data + maps_foff + 0xDCu, row_v, slide_period, start_phase_sec);
		dn_write_ce_tagref(out, toff, maps_foff + 0xDCu + 0x6Cu, 'bitm', mask_idx);

		if (out_grp) *out_grp = 'schi';
		snprintf(name, sizeof(name), "openforge\\day_night\\dual_shdr_%02d", wrap_serial);
		return openforge_cb_alloc_custom_tag(out, toff, scnr_off, 'schi', 'shdr', 0xFFFFFFFFu, name, def_foff, &h, &na);
	}
	return orig_idx;
}

static int dn_extract_ce_model_parts(
	struct forge_byte_buf const *out,
	uint32_t toff,
	uint32_t mod_foff,
	int target_node,
	float target_radius,
	int shdr_offset,
	int max_local_shdrs,
	struct dn_mesh_part *out_parts,
	int max_parts,
	float *io_max_u,
	float *io_max_v)
{
	uint32_t tag_base = openforge_cb_active_tag_base();
	real_matrix4x3 mats[MAXIMUM_NODES_PER_ANIMATION];
	int seen_geom[64];
	int seen_cnt = 0;
	int32_t node_cnt, reg_cnt, geom_cnt, part_cnt, out_cnt = 0, r, sgi, pi, vi;
	uint32_t nodes_va, reg_va, geom_va, parts_va, model_off, model_vtx_sz;
	float u_scl, v_scl, max_r = 0.0f;

	if (!out || !out_parts || max_parts <= 0 || max_local_shdrs <= 0 || mod_foff + 0xE8u > out->size)
		return 0;
	node_cnt = (int32_t)dn_r32(out->data + mod_foff + 0xB8u);
	nodes_va = dn_r32(out->data + mod_foff + 0xBCu);
	reg_cnt = (int32_t)dn_r32(out->data + mod_foff + 0xC4u);
	reg_va = dn_r32(out->data + mod_foff + 0xC8u);
	geom_cnt = (int32_t)dn_r32(out->data + mod_foff + 0xD0u);
	geom_va = dn_r32(out->data + mod_foff + 0xD4u);
	if (node_cnt <= 0 || nodes_va < tag_base || geom_cnt <= 0 || geom_va < tag_base)
		return 0;
	if (node_cnt > MAXIMUM_NODES_PER_ANIMATION) node_cnt = MAXIMUM_NODES_PER_ANIMATION;
	dn_eval_ce_model_node_matrices(out, toff, toff + (nodes_va - tag_base), node_cnt, mats);

	/* Collect unique highest-LOD geometry index from every region in painter's order */
	if (reg_cnt > 0 && reg_va >= tag_base)
	{
		for (r = 0; r < reg_cnt && seen_cnt < 64; r++)
		{
			uint32_t rf = toff + (reg_va - tag_base) + (uint32_t)r * 0x4Cu;
			int g_idx = -1, k, dup = 0;
			if (rf + 0x48u > out->size)
				break;
			{
				int32_t pc = (int32_t)dn_r32(out->data + rf + 0x40u);
				uint32_t pva = dn_r32(out->data + rf + 0x44u);
				if (pc > 0 && pva >= tag_base)
				{
					uint32_t pf = toff + (pva - tag_base);
					if (pf + 0x4Cu <= out->size)
					{
						uint32_t goff = (uint32_t)offsetof(struct model_region_permutation, geometry_indices);
						int16_t gi4 = (int16_t)(out->data[pf + goff + 8u] | (out->data[pf + goff + 9u] << 8));
						int16_t gi0 = (int16_t)(out->data[pf + goff + 0u] | (out->data[pf + goff + 1u] << 8));
						if (gi4 >= 0 && gi4 < geom_cnt) g_idx = gi4;
						else if (gi0 >= 0 && gi0 < geom_cnt) g_idx = gi0;
					}
				}
			}
			if (g_idx < 0 || g_idx >= geom_cnt)
				continue;
			for (k = 0; k < seen_cnt; k++)
			{
				if (seen_geom[k] == g_idx) { dup = 1; break; }
			}
			if (!dup)
				seen_geom[seen_cnt++] = g_idx;
		}
	}
	if (seen_cnt <= 0)
		seen_geom[seen_cnt++] = 0;

	memcpy(&u_scl, out->data + mod_foff + 0x30u, 4u);
	memcpy(&v_scl, out->data + mod_foff + 0x34u, 4u);
	if (u_scl <= 0.0001f && u_scl >= -0.0001f) u_scl = 1.0f;
	if (v_scl <= 0.0001f && v_scl >= -0.0001f) v_scl = 1.0f;

	model_off = dn_r32(out->data + toff + 0x14u);
	model_vtx_sz = dn_r32(out->data + toff + 0x1Cu);
	for (sgi = 0; sgi < seen_cnt && out_cnt < max_parts; sgi++)
	{
		uint32_t gf = toff + (geom_va - tag_base) + (uint32_t)seen_geom[sgi] * 0x30u;
		if (gf + 0x30u > out->size)
			continue;
		part_cnt = (int32_t)dn_r32(out->data + gf + 0x24u);
		parts_va = dn_r32(out->data + gf + 0x28u);
		if (part_cnt <= 0 || parts_va < tag_base)
			continue;
		for (pi = 0; pi < part_cnt && out_cnt < max_parts; pi++)
		{
			uint32_t pf = toff + (parts_va - tag_base) + (uint32_t)pi * 0x84u;
			int16_t orig_si, vtype;
			int32_t tri_cnt, vcnt, icnt;
			uint32_t irel, vrel;
			uint8_t local_cnt;
			uint8_t *verts;
			uint16_t *inds;
			if (pf + 0x84u > out->size) break;
			orig_si = (int16_t)(out->data[pf + 0x04u] | (out->data[pf + 0x05u] << 8));
			if ((orig_si >= 0 ? orig_si : 0) >= max_local_shdrs) continue;
			tri_cnt = (int32_t)dn_r32(out->data + pf + 0x48u);
			irel = dn_r32(out->data + pf + 0x4Cu);
			vtype = (int16_t)(out->data[pf + 0x54u] | (out->data[pf + 0x55u] << 8));
			vcnt = (int32_t)dn_r32(out->data + pf + 0x58u);
			vrel = dn_r32(out->data + pf + 0x64u);
			local_cnt = out->data[pf + 0x6Bu];
			if (vcnt <= 0 || tri_cnt <= 0) continue;
			icnt = tri_cnt + 2;
			if (model_off + model_vtx_sz + irel + (uint32_t)icnt * 2u > out->size) continue;
			verts = (uint8_t *)calloc((size_t)vcnt, 68u);
			inds = (uint16_t *)malloc((size_t)icnt * 2u);
			if (!verts || !inds) { free(verts); free(inds); continue; }
			if (vtype == 4)
			{
				if (model_off + vrel + (uint32_t)vcnt * 68u > out->size) { free(verts); free(inds); continue; }
				memcpy(verts, out->data + model_off + vrel, (size_t)vcnt * 68u);
			}
			else if (vtype == 5)
			{
				if (model_off + vrel + (uint32_t)vcnt * 32u > out->size) { free(verts); free(inds); continue; }
				rasterizer_geometry_uncompress_vertices(
					_rasterizer_vertex_type_model_compressed,
					vcnt, verts, (long)((uint32_t)vcnt * 68u),
					(void *)(out->data + model_off + vrel), (long)((uint32_t)vcnt * 32u));
			}
			else
			{
				free(verts); free(inds); continue;
			}
			memcpy(inds, out->data + model_off + model_vtx_sz + irel, (size_t)icnt * 2u);
			for (vi = 0; vi < vcnt; vi++)
			{
				uint8_t *vp = verts + (size_t)vi * 68u;
				float pos[3], nrm[3], bnm[3], tng[3], uv[2], r;
				int16_t n0 = (int16_t)(vp[0x38u] | (vp[0x39u] << 8));
				int gn = 0;
				real_matrix4x3 const *m;
				if (local_cnt > 0 && n0 >= 0 && n0 < (int16_t)local_cnt && n0 < 22)
					gn = (int)out->data[pf + 0x6Cu + (uint32_t)n0];
				else if (n0 >= 0)
					gn = (int)n0;
				if (gn < 0 || gn >= node_cnt) gn = 0;
				m = &mats[gn];
				memcpy(pos, vp + 0x00u, 12u);
				memcpy(nrm, vp + 0x0Cu, 12u);
				memcpy(bnm, vp + 0x18u, 12u);
				memcpy(tng, vp + 0x24u, 12u);
				memcpy(uv, vp + 0x30u, 8u);
				dn_xfm_pt(m, pos, pos);
				dn_xfm_vec_norm(m, nrm, nrm);
				dn_xfm_vec_norm(m, bnm, bnm);
				dn_xfm_vec_norm(m, tng, tng);
				uv[0] *= u_scl;
				uv[1] *= v_scl;
				if ((float)fabs((double)uv[0]) > *io_max_u) *io_max_u = (float)fabs((double)uv[0]);
				if ((float)fabs((double)uv[1]) > *io_max_v) *io_max_v = (float)fabs((double)uv[1]);
				r = (float)sqrt((double)(pos[0] * pos[0] + pos[1] * pos[1] + pos[2] * pos[2]));
				if (r > max_r) max_r = r;
				memcpy(vp + 0x00u, pos, 12u);
				memcpy(vp + 0x0Cu, nrm, 12u);
				memcpy(vp + 0x18u, bnm, 12u);
				memcpy(vp + 0x24u, tng, 12u);
				memcpy(vp + 0x30u, uv, 8u);
				dn_w16(vp + 0x38u, (uint16_t)target_node);
				dn_w16(vp + 0x3Au, 0u);
				dn_wf32(vp + 0x3Cu, 1.0f);
				dn_wf32(vp + 0x40u, 0.0f);
			}
			out_parts[out_cnt].verts = verts;
			out_parts[out_cnt].indices = inds;
			out_parts[out_cnt].vertex_count = vcnt;
			out_parts[out_cnt].index_count = icnt;
			out_parts[out_cnt].shader_index = (orig_si >= 0 ? orig_si : 0) + shdr_offset;
			out_parts[out_cnt].node_index = target_node;
			out_cnt++;
		}
	}

	if (max_r > 1.0f)
	{
		float s = target_radius / max_r;
		for (pi = 0; pi < out_cnt; pi++)
		{
			for (vi = 0; vi < out_parts[pi].vertex_count; vi++)
			{
				uint8_t *vp = out_parts[pi].verts + (size_t)vi * 68u;
				float pos[3];
				memcpy(pos, vp + 0x00u, 12u);
				pos[0] *= s; pos[1] *= s; pos[2] *= s;
				memcpy(vp + 0x00u, pos, 12u);
			}
		}
	}
	return out_cnt;
}

static int dn_bake_ce_dual_sky(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t scnr_off,
	struct openforge_day_night_state const *dn,
	int32_t orig_flare_idx,
	uint32_t orig_flare_naddr,
	int32_t *out_rig_shdr_idx,
	uint32_t *out_rig_shdr_grp)
{
	uint32_t toff, tag_base, scnr_foff;
	uint32_t *pix_mask, *pix_sun, *pix_moon, *pix_lut = NULL, *pix_star = NULL;
	int32_t mask_idx, sun_idx, moon_idx, lut_idx = -1, star_idx = -1;
	int32_t sh_sun, sh_moon, sh_pnight = -1, sh_pstars = -1;
	int32_t day_sky_idx = -1, night_sky_idx = -1, day_mod_idx = -1, night_mod_idx = -1;
	int32_t shdr_ids[DN_DUAL_MAX_SHADERS];
	uint32_t shdr_grps[DN_DUAL_MAX_SHADERS];
	struct dn_mesh_part parts[DN_DUAL_MAX_PARTS];
	uint32_t part_vrel[DN_DUAL_MAX_PARTS], part_irel[DN_DUAL_MAX_PARTS];
	int part_count = 0, shdr_count = 0, wrap_serial = 0, i, p;
	float max_u = 1.0f, max_v = 1.0f, slide_period, start_phase_sec;
	int32_t mod_idx, antr_idx, sky_idx;

	toff = *io_tag_data_offset;
	tag_base = openforge_cb_active_tag_base();
	scnr_foff = toff + scnr_off;

	/* Locate day sky (scenario->sky_references[0]) and optional donor night sky */
	{
		int32_t sref_cnt = (int32_t)dn_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, sky_references));
		uint32_t sref_va = dn_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, sky_references) + 4u);
		if (sref_cnt > 0 && sref_va >= tag_base)
		{
			uint32_t sh = dn_r32(out->data + toff + (sref_va - tag_base) + 0x0Cu);
			if (sh != 0xFFFFFFFFu) day_sky_idx = (int32_t)(sh & 0xFFFFu);
		}
	}
	if (dn->night_sky_tag_path[0])
		night_sky_idx = openforge_cb_out_find_tag(out, toff, 'sky ', dn->night_sky_tag_path);

	if (day_sky_idx >= 0)
	{
		uint32_t sva = dn_r32(out->data + toff + 0x28u + (uint32_t)day_sky_idx * 32u + 0x14u);
		if (sva >= tag_base)
		{
			uint32_t mh = dn_r32(out->data + toff + (sva - tag_base) + 0x0Cu);
			if (mh != 0xFFFFFFFFu) day_mod_idx = (int32_t)(mh & 0xFFFFu);
		}
	}
	if (night_sky_idx >= 0)
	{
		uint32_t sva = dn_r32(out->data + toff + 0x28u + (uint32_t)night_sky_idx * 32u + 0x14u);
		if (sva >= tag_base)
		{
			uint32_t mh = dn_r32(out->data + toff + (sva - tag_base) + 0x0Cu);
			if (mh != 0xFFFFFFFFu) night_mod_idx = (int32_t)(mh & 0xFFFFu);
		}
	}

	/* 1. Bake procedural bitmaps (8-row tod_mask, sun, moon, and procedural night fallback if needed) */
	pix_mask = (uint32_t *)malloc((size_t)(OF_DN_MASK_W * OF_DN_MASK_H) * 4u);
	pix_sun = (uint32_t *)malloc((size_t)(OF_DN_DISC_SZ * OF_DN_DISC_SZ) * 4u);
	pix_moon = (uint32_t *)malloc((size_t)(OF_DN_DISC_SZ * OF_DN_DISC_SZ) * 4u);
	if (night_mod_idx < 0)
	{
		pix_lut = (uint32_t *)malloc((size_t)(OF_DN_LUT_W * OF_DN_LUT_H) * 4u);
		pix_star = (uint32_t *)malloc((size_t)(OF_DN_STAR_SZ * OF_DN_STAR_SZ) * 4u);
	}
	if (!pix_mask || !pix_sun || !pix_moon || (night_mod_idx < 0 && (!pix_lut || !pix_star)))
	{
		free(pix_mask); free(pix_sun); free(pix_moon); free(pix_lut); free(pix_star);
		return 0;
	}
	openforge_dn_build_tod_mask_pixels(dn->palette, pix_mask);
	openforge_dn_build_sun_pixels(pix_sun);
	openforge_dn_build_moon_pixels(dn->palette, pix_moon);
	mask_idx = dn_bake_ce_bitmap(out, io_tag_data_offset, scnr_off, DN_MASK_BITM_PATH, OF_DN_MASK_W, OF_DN_MASK_H, pix_mask);
	sun_idx = dn_bake_ce_bitmap(out, io_tag_data_offset, scnr_off, DN_SUN_BITM_PATH, OF_DN_DISC_SZ, OF_DN_DISC_SZ, pix_sun);
	moon_idx = dn_bake_ce_bitmap(out, io_tag_data_offset, scnr_off, DN_MOON_BITM_PATH, OF_DN_DISC_SZ, OF_DN_DISC_SZ, pix_moon);
	if (night_mod_idx < 0)
	{
		openforge_dn_build_sky_lut_pixels(dn->palette, pix_lut);
		openforge_dn_build_star_pixels(pix_star);
		lut_idx = dn_bake_ce_bitmap(out, io_tag_data_offset, scnr_off, DN_LUT_BITM_PATH, OF_DN_LUT_W, OF_DN_LUT_H, pix_lut);
		star_idx = dn_bake_ce_bitmap(out, io_tag_data_offset, scnr_off, DN_STAR_BITM_PATH, OF_DN_STAR_SZ, OF_DN_STAR_SZ, pix_star);
	}
	free(pix_mask); free(pix_sun); free(pix_moon); free(pix_lut); free(pix_star);
	if (mask_idx < 0 || sun_idx < 0 || moon_idx < 0)
		return 0;

	toff = *io_tag_data_offset;
	slide_period = dn->cycle_period_sec * DN_SLIDE_PERIOD_SCALE;
	start_phase_sec = (dn->start_time_hours / 24.0f) * dn->cycle_period_sec;
	sh_sun = dn_bake_ce_schi(out, toff, scnr_off, DN_SHDR_SUN_PATH, 3, sun_idx, 1.0f, 0.0f, 0.0f, 0.0f, 2, -1, 1.0f, 0.0f, 0.0f);
	sh_moon = dn_bake_ce_schi(out, toff, scnr_off, DN_SHDR_MOON_PATH, 0, moon_idx, 1.0f, 0.0f, 0.0f, 0.0f, 2, -1, 1.0f, 0.0f, 0.0f);
	if (sh_sun < 0 || sh_moon < 0)
		return 0;
	if (out_rig_shdr_idx) *out_rig_shdr_idx = sh_sun;
	if (out_rig_shdr_grp) *out_rig_shdr_grp = 'schi';

	memset(parts, 0, sizeof(parts));
	/* 2. Night Sky shell (Node 1, R = 92,000) */
	if (night_mod_idx >= 0)
	{
		uint32_t mva = dn_r32(out->data + toff + 0x28u + (uint32_t)night_mod_idx * 32u + 0x14u);
		if (mva >= tag_base)
		{
			uint32_t mfoff = toff + (mva - tag_base);
			int32_t nsh_cnt = (int32_t)dn_r32(out->data + mfoff + 0xDCu);
			uint32_t nsh_va = dn_r32(out->data + mfoff + 0xE0u);
			int n_off = shdr_count;
			int max_n_shdrs = (DN_DUAL_MAX_SHADERS - 2) / 2;
			int max_n_parts = (DN_DUAL_MAX_PARTS - 2) / 2;
			int n_added = 0;
			if (nsh_cnt > 0 && nsh_va >= tag_base)
			{
				for (i = 0; i < nsh_cnt && n_added < max_n_shdrs && shdr_count < DN_DUAL_MAX_SHADERS - 2; i++)
				{
					uint32_t sr = toff + (nsh_va - tag_base) + (uint32_t)i * 0x20u;
					uint32_t grp = dn_r32(out->data + sr + 0x00u), wgrp = grp;
					uint32_t sh = dn_r32(out->data + sr + 0x0Cu);
					int32_t sidx = (sh != 0xFFFFFFFFu) ? (int32_t)(sh & 0xFFFFu) : -1;
					shdr_ids[shdr_count] = dn_wrap_ce_sky_shader(out, toff, scnr_off, sidx, grp, 0, mask_idx, slide_period, start_phase_sec, wrap_serial++, &wgrp);
					shdr_grps[shdr_count] = wgrp;
					shdr_count++;
					n_added++;
				}
			}
			mva = dn_r32(out->data + toff + 0x28u + (uint32_t)night_mod_idx * 32u + 0x14u);
			part_count += dn_extract_ce_model_parts(
				out, toff, toff + (mva - tag_base), 1, DN_DUAL_NIGHT_RAD, n_off, n_added,
				&parts[part_count], max_n_parts, &max_u, &max_v);
		}
	}
	else if (lut_idx >= 0 && star_idx >= 0)
	{
		sh_pnight = dn_bake_ce_schi(out, toff, scnr_off, DN_SHDR_SKY_PATH, 0, lut_idx, 1.0f, 0.0f, 0.0f, 0.0f, 1, -1, 1.0f, 0.0f, 0.0f);
		sh_pstars = dn_bake_ce_schi(out, toff, scnr_off, DN_SHDR_STARS_PATH, 3, star_idx, 3.0f, 0.0f, 0.0f, 0.0f, 0, mask_idx, slide_period, start_phase_sec, 0.0625f);
		if (sh_pnight >= 0 && sh_pstars >= 0)
		{
			shdr_ids[shdr_count] = sh_pnight; shdr_grps[shdr_count] = 'schi';
			dn_build_dome_part(&parts[part_count++], DN_DUAL_NIGHT_RAD, 20, 10, DN_PI, 1.0f, 1, shdr_count, 1);
			shdr_count++;
			shdr_ids[shdr_count] = sh_pstars; shdr_grps[shdr_count] = 'schi';
			dn_build_dome_part(&parts[part_count++], DN_DUAL_NIGHT_RAD * 0.985f, 16, 6, DN_PI * 0.52f, 3.0f, 0, shdr_count, 1);
			shdr_count++;
		}
	}

	/* 3. Day Sky shell (Node 2, R = 87,000) */
	if (day_mod_idx >= 0)
	{
		uint32_t mva = dn_r32(out->data + toff + 0x28u + (uint32_t)day_mod_idx * 32u + 0x14u);
		if (mva >= tag_base)
		{
			uint32_t mfoff = toff + (mva - tag_base);
			int32_t dsh_cnt = (int32_t)dn_r32(out->data + mfoff + 0xDCu);
			uint32_t dsh_va = dn_r32(out->data + mfoff + 0xE0u);
			int d_off = shdr_count;
			int d_added = 0;
			if (dsh_cnt > 0 && dsh_va >= tag_base)
			{
				for (i = 0; i < dsh_cnt && shdr_count < DN_DUAL_MAX_SHADERS - 2; i++)
				{
					uint32_t sr = toff + (dsh_va - tag_base) + (uint32_t)i * 0x20u;
					uint32_t grp = dn_r32(out->data + sr + 0x00u), wgrp = grp;
					uint32_t sh = dn_r32(out->data + sr + 0x0Cu);
					int32_t sidx = (sh != 0xFFFFFFFFu) ? (int32_t)(sh & 0xFFFFu) : -1;
					shdr_ids[shdr_count] = dn_wrap_ce_sky_shader(out, toff, scnr_off, sidx, grp, 1, mask_idx, slide_period, start_phase_sec, wrap_serial++, &wgrp);
					shdr_grps[shdr_count] = wgrp;
					shdr_count++;
					d_added++;
				}
			}
			mva = dn_r32(out->data + toff + 0x28u + (uint32_t)day_mod_idx * 32u + 0x14u);
			if (DN_DUAL_MAX_PARTS - 2 - part_count > 0 && d_added > 0)
			{
				part_count += dn_extract_ce_model_parts(
					out, toff, toff + (mva - tag_base), 2, DN_DUAL_DAY_RAD, d_off, d_added,
					&parts[part_count], DN_DUAL_MAX_PARTS - 2 - part_count, &max_u, &max_v);
			}
		}
	}

	/* 4. Orbiting Sun & Moon discs (Node 3, R = 83,000) */
	if (shdr_count + 2 <= DN_DUAL_MAX_SHADERS && part_count + 2 <= DN_DUAL_MAX_PARTS)
	{
		shdr_ids[shdr_count] = sh_sun; shdr_grps[shdr_count] = 'schi';
		dn_build_billboard_part(&parts[part_count++], DN_DUAL_DISC_RAD, 0.0f, 0.0f, 12000.0f, shdr_count, 3);
		shdr_count++;
		if (dn->sky_extras <= OF_DN_EXTRAS_NO_CLOUDS)
		{
			shdr_ids[shdr_count] = sh_moon; shdr_grps[shdr_count] = 'schi';
			dn_build_billboard_part(&parts[part_count++], -DN_DUAL_DISC_RAD, 0.0f, 0.0f, 9200.0f, shdr_count, 3);
			shdr_count++;
		}
	}
	if (part_count <= 0 || shdr_count <= 0)
		return 0;

	/* Normalize UVs and splice uncompressed 68-byte verts + strips */
	for (p = 0; p < part_count; p++)
	{
		int vi;
		for (vi = 0; vi < parts[p].vertex_count; vi++)
		{
			uint8_t *vp = parts[p].verts + (size_t)vi * 68u;
			float uv[2];
			memcpy(uv, vp + 0x30u, 8u);
			uv[0] /= max_u;
			uv[1] /= max_v;
			memcpy(vp + 0x30u, uv, 8u);
		}
		if (!openforge_cb_splice_model_raw(
				out, io_tag_data_offset,
				parts[p].verts, (uint32_t)parts[p].vertex_count * 68u,
				parts[p].indices, (uint32_t)parts[p].index_count * 2u,
				&part_vrel[p], &part_irel[p]))
		{
			int k;
			for (k = 0; k < part_count; k++) dn_free_part(&parts[k]);
			return 0;
		}
	}

	toff = *io_tag_data_offset;
	scnr_foff = toff + scnr_off;

	/* 5. Allocate 4-node CE 'mod2' */
	{
		uint32_t m_foff = openforge_cb_buf_alloc(out, 0xE8u, 4u);
		uint32_t nodes_foff = openforge_cb_buf_alloc(out, 4u * 0x9Cu, 4u);
		uint32_t mkrs_foff = openforge_cb_buf_alloc(out, 0x40u, 4u);
		uint32_t minst_foff = openforge_cb_buf_alloc(out, 0x20u, 4u);
		uint32_t reg_foff = openforge_cb_buf_alloc(out, 0x4Cu, 4u);
		uint32_t perm_foff = openforge_cb_buf_alloc(out, 0x58u, 4u);
		uint32_t geom_foff = openforge_cb_buf_alloc(out, 0x30u, 4u);
		uint32_t prts_foff = openforge_cb_buf_alloc(out, (uint32_t)part_count * 0x84u, 4u);
		uint32_t shdr_foff = openforge_cb_buf_alloc(out, (uint32_t)shdr_count * 0x20u, 4u);
		uint32_t h = 0xFFFFFFFFu, na = 0u;
		float q_night[4], q_day[4];

		if (!m_foff || !nodes_foff || !mkrs_foff || !minst_foff || !reg_foff || !perm_foff || !geom_foff || !prts_foff || !shdr_foff)
		{
			for (p = 0; p < part_count; p++) dn_free_part(&parts[p]);
			return 0;
		}
		memset(out->data + m_foff, 0, 0xE8u);
		memset(out->data + nodes_foff, 0, 4u * 0x9Cu);
		memset(out->data + mkrs_foff, 0, 0x40u);
		memset(out->data + minst_foff, 0, 0x20u);
		memset(out->data + reg_foff, 0, 0x4Cu);
		memset(out->data + perm_foff, 0, 0x58u);
		memset(out->data + geom_foff, 0, 0x30u);
		memset(out->data + prts_foff, 0, (size_t)part_count * 0x84u);
		memset(out->data + shdr_foff, 0, (size_t)shdr_count * 0x20u);

		openforge_dn_euler_to_halo_quat(dn->night_sky_yaw_deg, dn->night_sky_pitch_deg, dn->night_sky_roll_deg, q_night);
		openforge_dn_euler_to_halo_quat(dn->day_sky_yaw_deg, dn->day_sky_pitch_deg, dn->day_sky_roll_deg, q_day);

		snprintf((char *)(out->data + nodes_foff + 0 * 0x9Cu), 32, "sky_root");
		dn_w16(out->data + nodes_foff + 0 * 0x9Cu + 0x20u, 0xFFFFu);
		dn_w16(out->data + nodes_foff + 0 * 0x9Cu + 0x22u, 1u);
		dn_w16(out->data + nodes_foff + 0 * 0x9Cu + 0x24u, 0xFFFFu);
		dn_wf32(out->data + nodes_foff + 0 * 0x9Cu + 0x40u, 1.0f);
		dn_write_ce_node_identity_inv(out->data + nodes_foff + 0 * 0x9Cu);

		snprintf((char *)(out->data + nodes_foff + 1 * 0x9Cu), 32, "night_sky_root");
		dn_w16(out->data + nodes_foff + 1 * 0x9Cu + 0x20u, 2u);
		dn_w16(out->data + nodes_foff + 1 * 0x9Cu + 0x22u, 0xFFFFu);
		dn_w16(out->data + nodes_foff + 1 * 0x9Cu + 0x24u, 0u);
		memcpy(out->data + nodes_foff + 1 * 0x9Cu + 0x34u, q_night, 16u);
		dn_write_ce_node_identity_inv(out->data + nodes_foff + 1 * 0x9Cu);

		snprintf((char *)(out->data + nodes_foff + 2 * 0x9Cu), 32, "day_sky_root");
		dn_w16(out->data + nodes_foff + 2 * 0x9Cu + 0x20u, 3u);
		dn_w16(out->data + nodes_foff + 2 * 0x9Cu + 0x22u, 0xFFFFu);
		dn_w16(out->data + nodes_foff + 2 * 0x9Cu + 0x24u, 0u);
		memcpy(out->data + nodes_foff + 2 * 0x9Cu + 0x34u, q_day, 16u);
		dn_write_ce_node_identity_inv(out->data + nodes_foff + 2 * 0x9Cu);

		snprintf((char *)(out->data + nodes_foff + 3 * 0x9Cu), 32, "sun_orbit");
		dn_w16(out->data + nodes_foff + 3 * 0x9Cu + 0x20u, 0xFFFFu);
		dn_w16(out->data + nodes_foff + 3 * 0x9Cu + 0x22u, 0xFFFFu);
		dn_w16(out->data + nodes_foff + 3 * 0x9Cu + 0x24u, 0u);
		dn_wf32(out->data + nodes_foff + 3 * 0x9Cu + 0x40u, 1.0f);
		dn_write_ce_node_identity_inv(out->data + nodes_foff + 3 * 0x9Cu);

		snprintf((char *)(out->data + mkrs_foff), 32, "sun_flare");
		dn_w32(out->data + mkrs_foff + 0x34u, 1u);
		dn_w32(out->data + mkrs_foff + 0x38u, tag_base + (minst_foff - toff));
		out->data[minst_foff + 0x02u] = 3u;
		dn_wf32(out->data + minst_foff + 0x04u, DN_DUAL_DISC_RAD);
		dn_wf32(out->data + minst_foff + 0x1Cu, 1.0f);

		snprintf((char *)(out->data + reg_foff), 32, "default");
		dn_w32(out->data + reg_foff + 0x40u, 1u);
		dn_w32(out->data + reg_foff + 0x44u, tag_base + (perm_foff - toff));
		snprintf((char *)(out->data + perm_foff), 32, "default");

		for (p = 0; p < part_count; p++)
		{
			uint32_t pf = prts_foff + (uint32_t)p * 0x84u;
			dn_w16(out->data + pf + 0x04u, (uint16_t)parts[p].shader_index);
			out->data[pf + 0x06u] = (uint8_t)(p > 0 ? p - 1 : 0xFF);
			out->data[pf + 0x07u] = (uint8_t)(p + 1 < part_count ? p + 1 : 0xFF);
			dn_w16(out->data + pf + 0x08u, (uint16_t)parts[p].node_index);
			dn_w16(out->data + pf + 0x0Au, 0u);
			dn_wf32(out->data + pf + 0x0Cu, 1.0f);
			dn_w16(out->data + pf + 0x44u, 1u);
			dn_w32(out->data + pf + 0x48u, (uint32_t)(parts[p].index_count - 2));
			dn_w32(out->data + pf + 0x4Cu, part_irel[p]);
			dn_w16(out->data + pf + 0x54u, 4u);
			dn_w32(out->data + pf + 0x58u, (uint32_t)parts[p].vertex_count);
			dn_w32(out->data + pf + 0x64u, part_vrel[p]);
			dn_free_part(&parts[p]);
		}
		dn_w32(out->data + geom_foff + 0x24u, (uint32_t)part_count);
		dn_w32(out->data + geom_foff + 0x28u, tag_base + (prts_foff - toff));

		for (p = 0; p < shdr_count; p++)
			dn_write_ce_tagref(out, toff, shdr_foff + (uint32_t)p * 0x20u, shdr_grps[p], shdr_ids[p]);

		dn_w32(out->data + m_foff + 0x04u, 0x0F0F2442u);
		dn_wf32(out->data + m_foff + 0x30u, max_u);
		dn_wf32(out->data + m_foff + 0x34u, max_v);
		dn_w32(out->data + m_foff + 0xACu, 1u);
		dn_w32(out->data + m_foff + 0xB0u, tag_base + (mkrs_foff - toff));
		dn_w32(out->data + m_foff + 0xB8u, 4u);
		dn_w32(out->data + m_foff + 0xBCu, tag_base + (nodes_foff - toff));
		dn_w32(out->data + m_foff + 0xC4u, 1u);
		dn_w32(out->data + m_foff + 0xC8u, tag_base + (reg_foff - toff));
		dn_w32(out->data + m_foff + 0xD0u, 1u);
		dn_w32(out->data + m_foff + 0xD4u, tag_base + (geom_foff - toff));
		dn_w32(out->data + m_foff + 0xDCu, (uint32_t)shdr_count);
		dn_w32(out->data + m_foff + 0xE0u, tag_base + (shdr_foff - toff));

		mod_idx = openforge_cb_alloc_custom_tag(out, toff, scnr_off, 'mod2', 0xFFFFFFFFu, 0xFFFFFFFFu, DN_DUAL_SKY_MOD_PATH, m_foff, &h, &na);
		if (mod_idx < 0) return 0;
	}

	/* 6. Allocate 4-node CE 'antr' */
	{
		int spin = dn->night_sky_spin ? 1 : 0;
		uint32_t fsz = (uint32_t)(spin ? OF_DN_DUAL_ANIM_FRAME_SIZE_SPIN : OF_DN_DUAL_ANIM_FRAME_SIZE_LOCKED);
		uint32_t ag_foff = openforge_cb_buf_alloc(out, 0x80u, 4u);
		uint32_t an_foff = openforge_cb_buf_alloc(out, 4u * 0x40u, 4u);
		uint32_t a_foff = openforge_cb_buf_alloc(out, 0xB4u, 4u);
		uint32_t fd_foff = openforge_cb_buf_alloc(out, (uint32_t)OF_DN_ANIM_FRAMES * fsz, 4u);
		uint32_t h = 0xFFFFFFFFu, na = 0u;
		if (!ag_foff || !an_foff || !a_foff || !fd_foff) return 0;
		memset(out->data + ag_foff, 0, 0x80u);
		memset(out->data + an_foff, 0, 4u * 0x40u);
		memset(out->data + a_foff, 0, 0xB4u);
		openforge_dn_build_dual_antr_frames(dn, OF_DN_ANIM_FRAMES, out->data + fd_foff);

		snprintf((char *)(out->data + an_foff + 0 * 0x40u), 32, "sky_root");
		dn_w16(out->data + an_foff + 0 * 0x40u + 0x20u, 0xFFFFu);
		dn_w16(out->data + an_foff + 0 * 0x40u + 0x22u, 1u);
		dn_w16(out->data + an_foff + 0 * 0x40u + 0x24u, 0xFFFFu);
		snprintf((char *)(out->data + an_foff + 1 * 0x40u), 32, "night_sky_root");
		dn_w16(out->data + an_foff + 1 * 0x40u + 0x20u, 2u);
		dn_w16(out->data + an_foff + 1 * 0x40u + 0x22u, 0xFFFFu);
		dn_w16(out->data + an_foff + 1 * 0x40u + 0x24u, 0u);
		snprintf((char *)(out->data + an_foff + 2 * 0x40u), 32, "day_sky_root");
		dn_w16(out->data + an_foff + 2 * 0x40u + 0x20u, 3u);
		dn_w16(out->data + an_foff + 2 * 0x40u + 0x22u, 0xFFFFu);
		dn_w16(out->data + an_foff + 2 * 0x40u + 0x24u, 0u);
		snprintf((char *)(out->data + an_foff + 3 * 0x40u), 32, "sun_orbit");
		dn_w16(out->data + an_foff + 3 * 0x40u + 0x20u, 0xFFFFu);
		dn_w16(out->data + an_foff + 3 * 0x40u + 0x22u, 0xFFFFu);
		dn_w16(out->data + an_foff + 3 * 0x40u + 0x24u, 0u);

		snprintf((char *)(out->data + a_foff), 32, "dual_orbit");
		dn_w16(out->data + a_foff + 0x20u, 1u);
		dn_w16(out->data + a_foff + 0x22u, OF_DN_ANIM_FRAMES);
		dn_w16(out->data + a_foff + 0x24u, (uint16_t)fsz);
		dn_w32(out->data + a_foff + 0x28u, 0x0F0F2442u);
		dn_w16(out->data + a_foff + 0x2Cu, 4u);
		dn_w16(out->data + a_foff + 0x38u, 0xFFFFu);
		dn_w16(out->data + a_foff + 0x3Cu, 0xFFFFu);
		dn_w16(out->data + a_foff + 0x42u, 0xFFFFu);
		dn_w32(out->data + a_foff + 0x6Cu, spin ? 0x0Au : 0x08u);
		dn_w32(out->data + a_foff + 0xA0u, (uint32_t)OF_DN_ANIM_FRAMES * fsz);
		dn_w32(out->data + a_foff + 0xACu, tag_base + (fd_foff - toff));

		dn_w32(out->data + ag_foff + 0x68u, 4u);
		dn_w32(out->data + ag_foff + 0x6Cu, tag_base + (an_foff - toff));
		dn_w32(out->data + ag_foff + 0x74u, 1u);
		dn_w32(out->data + ag_foff + 0x78u, tag_base + (a_foff - toff));

		antr_idx = openforge_cb_alloc_custom_tag(out, toff, scnr_off, 'antr', 0xFFFFFFFFu, 0xFFFFFFFFu, DN_DUAL_SKY_ANTR_PATH, ag_foff, &h, &na);
		if (antr_idx < 0) return 0;
	}

	/* 7. Allocate CE 'sky ' tag & bind scenario->sky_references[0] */
	{
		uint32_t s_foff = openforge_cb_buf_alloc(out, 0xD0u, 4u);
		uint32_t sa_foff = openforge_cb_buf_alloc(out, 0x24u, 4u);
		uint32_t sl_foff = openforge_cb_buf_alloc(out, 0x74u, 4u);
		uint32_t h = 0xFFFFFFFFu, na = 0u;
		int32_t sref_cnt;
		uint32_t sref_va;
		if (!s_foff || !sa_foff || !sl_foff) return 0;
		memset(out->data + s_foff, 0, 0xD0u);
		memset(out->data + sa_foff, 0, 0x24u);
		memset(out->data + sl_foff, 0, 0x74u);
		openforge_cb_init_schema_null_refs(out, toff, 'sky ', s_foff);

		dn_write_ce_tagref(out, toff, s_foff + 0x00u, 'mod2', mod_idx);
		dn_write_ce_tagref(out, toff, s_foff + 0x10u, 'antr', antr_idx);
		{
			float fog_rgb[3], fog_d = 0.35f, fog_s = 25.0f, fog_o = 260.0f;
			if (!openforge_env_get_outdoor_fog_override(fog_rgb, &fog_d, &fog_s, &fog_o))
				openforge_dn_sample_fog(dn->palette, dn->start_time_hours, fog_rgb, &fog_d, &fog_s, &fog_o);
			dn_wf32(out->data + s_foff + 0x58u, fog_rgb[0]);
			dn_wf32(out->data + s_foff + 0x5Cu, fog_rgb[1]);
			dn_wf32(out->data + s_foff + 0x60u, fog_rgb[2]);
			dn_wf32(out->data + s_foff + 0x6Cu, fog_d);
			dn_wf32(out->data + s_foff + 0x70u, fog_s);
			dn_wf32(out->data + s_foff + 0x74u, fog_o);
		}
		dn_w16(out->data + sa_foff + 0x00u, 0u);
		dn_wf32(out->data + sa_foff + 0x04u, dn->cycle_period_sec);
		dn_w32(out->data + s_foff + 0xB8u, 1u);
		dn_w32(out->data + s_foff + 0xBCu, tag_base + (sa_foff - toff));
		if (orig_flare_idx >= 0)
		{
			dn_write_ce_tagref(out, toff, sl_foff + 0x00u, 'lens', orig_flare_idx);
			if (orig_flare_naddr) dn_w32(out->data + sl_foff + 0x04u, orig_flare_naddr);
		}
		else
		{
			dn_write_ce_tagref(out, toff, sl_foff + 0x00u, 'lens', -1);
		}
		snprintf((char *)(out->data + sl_foff + 0x10u), 32, "sun_flare");
		dn_w32(out->data + sl_foff + 0x4Cu, (dn->lighting_style == OF_DN_LIGHT_DARK_SUN_MOON) ? 0u : 1u);
		dn_wf32(out->data + sl_foff + 0x50u, 1.0f);
		dn_wf32(out->data + sl_foff + 0x54u, 0.94f);
		dn_wf32(out->data + sl_foff + 0x58u, 0.84f);
		dn_wf32(out->data + sl_foff + 0x5Cu, (dn->lighting_style == OF_DN_LIGHT_DARK_SUN_MOON) ? 0.0f : 1.0f);
		dn_wf32(out->data + sl_foff + 0x68u, 0.8f);
		dn_wf32(out->data + sl_foff + 0x6Cu, 0.9f);
		dn_w32(out->data + s_foff + 0xC4u, 1u);
		dn_w32(out->data + s_foff + 0xC8u, tag_base + (sl_foff - toff));

		sky_idx = openforge_cb_alloc_custom_tag(out, toff, scnr_off, 'sky ', 0xFFFFFFFFu, 0xFFFFFFFFu, DN_DUAL_SKY_TAG_PATH, s_foff, &h, &na);
		if (sky_idx < 0) return 0;

		scnr_foff = toff + scnr_off;
		sref_cnt = (int32_t)dn_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, sky_references));
		sref_va = dn_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, sky_references) + 4u);
		if (sref_cnt == 0)
		{
			uint32_t r0 = openforge_cb_append_element(out, toff, scnr_foff, (uint32_t)offsetof(struct scenario, sky_references), 16u);
			if (r0) dn_write_ce_tagref(out, toff, r0, 'sky ', sky_idx);
		}
		else if (sref_va >= tag_base)
		{
			int32_t si;
			for (si = 0; si < sref_cnt; si++)
				dn_write_ce_tagref(out, toff, toff + (sref_va - tag_base) + (uint32_t)si * 16u, 'sky ', sky_idx);
		}
	}
	return 1;
}

int openforge_dn_bake_into_ce(
	struct forge_byte_buf *out,
	uint32_t *io_tag_data_offset,
	uint32_t *io_scnr_off,
	struct openforge_day_night_state const *dn)
{
	uint32_t toff, scnr_off, scnr_foff, tag_base;
	int32_t rig_shdr_idx = -1;
	uint32_t rig_shdr_grp = 'schi';
	int32_t orig_flare_idx = -1;
	uint32_t orig_flare_naddr = 0u;
	int keep_sky, dual_sky;

	if (!out || !out->data || !io_tag_data_offset || !io_scnr_off || !dn || !dn->enabled)
		return 1;

	toff = *io_tag_data_offset;
	scnr_off = *io_scnr_off;
	tag_base = openforge_cb_active_tag_base();
	scnr_foff = toff + scnr_off;
	if (scnr_foff + sizeof(struct scenario) > out->size)
		return 0;

	keep_sky = (dn->mode == OF_DN_MODE_MOVING_SUN_KEEP_SKY) ? 1 : 0;
	dual_sky = (dn->mode == OF_DN_MODE_DUAL_SKY_BLEND) ? 1 : 0;

	/* Avoid double-baking per mode */
	if (dual_sky && openforge_cb_out_find_tag(out, toff, 'sky ', DN_DUAL_SKY_TAG_PATH) >= 0)
		return 1;
	if (!keep_sky && !dual_sky && openforge_cb_out_find_tag(out, toff, 'sky ', DN_SKY_TAG_PATH) >= 0)
		return 1;
	if (keep_sky && openforge_cb_out_find_tag(out, toff, 'mach', DN_RIG_MACH_PATH) >= 0)
		return 1;

	/* Grab base map's sun lens flare reference if present */
	{
		int32_t sref_cnt = (int32_t)dn_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, sky_references));
		uint32_t sref_va = dn_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, sky_references) + 4u);
		if (sref_cnt > 0 && sref_va >= tag_base)
		{
			uint32_t r0 = toff + (sref_va - tag_base);
			uint32_t sh = dn_r32(out->data + r0 + 0x0Cu);
			if (sh != 0xFFFFFFFFu)
			{
				uint32_t sio = toff + 0x28u + (sh & 0xFFFFu) * 32u;
				uint32_t sva = dn_r32(out->data + sio + 0x14u);
				if (sva >= tag_base)
				{
					uint32_t sf = toff + (sva - tag_base);
					int32_t lc = (int32_t)dn_r32(out->data + sf + 0xC4u);
					uint32_t lva = dn_r32(out->data + sf + 0xC8u);
					if (lc > 0 && lva >= tag_base)
					{
						uint32_t l0 = toff + (lva - tag_base);
						uint32_t fh = dn_r32(out->data + l0 + 0x0Cu);
						if (fh != 0xFFFFFFFFu)
						{
							orig_flare_idx = (int32_t)(fh & 0xFFFFu);
							orig_flare_naddr = dn_r32(out->data + l0 + 0x04u);
						}
					}
				}
			}
		}
	}

	openforge_cb_ensure_tag_names_relocated(out, toff);

	/* Steps 1-6: Full dynamic sky dome replacement, Dual-Sky crossfade, or Keep-Sky */
	if (dual_sky)
	{
		if (!dn_bake_ce_dual_sky(out, io_tag_data_offset, scnr_off, dn, orig_flare_idx, orig_flare_naddr, &rig_shdr_idx, &rig_shdr_grp))
			return 0;
		toff = *io_tag_data_offset;
		scnr_foff = toff + scnr_off;
	}
	else if (!keep_sky)
	{
		uint32_t *pix_lut, *pix_mask, *pix_cloud, *pix_star, *pix_sun, *pix_moon;
		int32_t lut_idx, mask_idx, cloud_idx, star_idx, sun_idx, moon_idx;
		int32_t sh_sky, sh_stars, sh_clouds, sh_sun, sh_moon;
		int32_t mod_idx, antr_idx, sky_idx;
		float start_phase_sec;
		struct dn_mesh_part parts[5];
		uint32_t part_vrel[5], part_irel[5];
		int part_count = 0, p;

		/* 1. Bake procedural bitmaps */
		pix_lut = (uint32_t *)malloc((size_t)(OF_DN_LUT_W * OF_DN_LUT_H) * 4u);
		pix_mask = (uint32_t *)malloc((size_t)(OF_DN_MASK_W * OF_DN_MASK_H) * 4u);
		pix_cloud = (uint32_t *)malloc((size_t)(OF_DN_CLOUD_SZ * OF_DN_CLOUD_SZ) * 4u);
		pix_star = (uint32_t *)malloc((size_t)(OF_DN_STAR_SZ * OF_DN_STAR_SZ) * 4u);
		pix_sun = (uint32_t *)malloc((size_t)(OF_DN_DISC_SZ * OF_DN_DISC_SZ) * 4u);
		pix_moon = (uint32_t *)malloc((size_t)(OF_DN_DISC_SZ * OF_DN_DISC_SZ) * 4u);
		if (!pix_lut || !pix_mask || !pix_cloud || !pix_star || !pix_sun || !pix_moon)
		{
			free(pix_lut); free(pix_mask); free(pix_cloud); free(pix_star); free(pix_sun); free(pix_moon);
			return 0;
		}

		openforge_dn_build_sky_lut_pixels(dn->palette, pix_lut);
		openforge_dn_build_tod_mask_pixels(dn->palette, pix_mask);
		openforge_dn_build_cloud_pixels(pix_cloud);
		openforge_dn_build_star_pixels(pix_star);
		openforge_dn_build_sun_pixels(pix_sun);
		openforge_dn_build_moon_pixels(dn->palette, pix_moon);

		lut_idx = dn_bake_ce_bitmap(out, io_tag_data_offset, scnr_off, DN_LUT_BITM_PATH, OF_DN_LUT_W, OF_DN_LUT_H, pix_lut);
		mask_idx = dn_bake_ce_bitmap(out, io_tag_data_offset, scnr_off, DN_MASK_BITM_PATH, OF_DN_MASK_W, OF_DN_MASK_H, pix_mask);
		cloud_idx = dn_bake_ce_bitmap(out, io_tag_data_offset, scnr_off, DN_CLOUD_BITM_PATH, OF_DN_CLOUD_SZ, OF_DN_CLOUD_SZ, pix_cloud);
		star_idx = dn_bake_ce_bitmap(out, io_tag_data_offset, scnr_off, DN_STAR_BITM_PATH, OF_DN_STAR_SZ, OF_DN_STAR_SZ, pix_star);
		sun_idx = dn_bake_ce_bitmap(out, io_tag_data_offset, scnr_off, DN_SUN_BITM_PATH, OF_DN_DISC_SZ, OF_DN_DISC_SZ, pix_sun);
		moon_idx = dn_bake_ce_bitmap(out, io_tag_data_offset, scnr_off, DN_MOON_BITM_PATH, OF_DN_DISC_SZ, OF_DN_DISC_SZ, pix_moon);
		free(pix_lut); free(pix_mask); free(pix_cloud); free(pix_star); free(pix_sun); free(pix_moon);

		if (lut_idx < 0 || mask_idx < 0 || cloud_idx < 0 || star_idx < 0 || sun_idx < 0 || moon_idx < 0)
			return 0;

		/* 2. Bake shaders (all unlit two-sided 'schi' to match stock CE skies & eliminate culling) */
		toff = *io_tag_data_offset;
		start_phase_sec = (dn->start_time_hours / 24.0f) * dn->cycle_period_sec;
		{
			float slide_period = dn->cycle_period_sec * DN_SLIDE_PERIOD_SCALE;
			sh_sky = dn_bake_ce_schi(out, toff, scnr_off, DN_SHDR_SKY_PATH, 0, lut_idx, 1.0f, slide_period, start_phase_sec, 0.0f, 1, -1, 1.0f, 0.0f, 0.0f);
			sh_stars = dn_bake_ce_schi(out, toff, scnr_off, DN_SHDR_STARS_PATH, 3, star_idx, 3.0f, 0.0f, 0.0f, 0.0f, 0, mask_idx, slide_period, start_phase_sec, 0.0625f);
			sh_clouds = dn_bake_ce_schi(out, toff, scnr_off, DN_SHDR_CLOUDS_PATH, 0, cloud_idx, 2.0f, 34.0f, 0.0f, 39.0f, 0, mask_idx, slide_period, start_phase_sec, 0.1875f);
			sh_sun = dn_bake_ce_schi(out, toff, scnr_off, DN_SHDR_SUN_PATH, 3, sun_idx, 1.0f, 0.0f, 0.0f, 0.0f, 2, -1, 1.0f, 0.0f, 0.0f);
			sh_moon = dn_bake_ce_schi(out, toff, scnr_off, DN_SHDR_MOON_PATH, 0, moon_idx, 1.0f, 0.0f, 0.0f, 0.0f, 2, -1, 1.0f, 0.0f, 0.0f);
		}
		if (sh_sky < 0 || sh_stars < 0 || sh_clouds < 0 || sh_sun < 0 || sh_moon < 0)
			return 0;
		rig_shdr_idx = sh_sun;
		rig_shdr_grp = 'schi';

		/* 3. Splice procedural 'mod2' geometry into model data region */
		memset(parts, 0, sizeof(parts));
		dn_build_dome_part(&parts[part_count++], OF_DN_SKY_RADIUS, 24, 12, DN_PI, 1.0f, 1, 0, 0);
		if (dn->sky_extras <= OF_DN_EXTRAS_NO_CLOUDS)
			dn_build_dome_part(&parts[part_count++], OF_DN_SKY_RADIUS * 0.985f, 16, 6, DN_PI * 0.52f, 3.0f, 0, 1, 2);
		if (dn->sky_extras == OF_DN_EXTRAS_ALL)
			dn_build_dome_part(&parts[part_count++], OF_DN_SKY_RADIUS * 0.972f, 16, 6, DN_PI * 0.52f, 2.0f, 0, 2, 0);
		dn_build_billboard_part(&parts[part_count++], 86000.0f, 0.0f, 0.0f, 12500.0f, 3, 1);
		if (dn->sky_extras <= OF_DN_EXTRAS_NO_CLOUDS)
			dn_build_billboard_part(&parts[part_count++], -86000.0f, 0.0f, 0.0f, 9500.0f, 4, 1);

		for (p = 0; p < part_count; p++)
		{
			if (!openforge_cb_splice_model_raw(
					out, io_tag_data_offset,
					parts[p].verts, (uint32_t)parts[p].vertex_count * 68u,
					parts[p].indices, (uint32_t)parts[p].index_count * 2u,
					&part_vrel[p], &part_irel[p]))
			{
				int k;
				for (k = 0; k < part_count; k++) dn_free_part(&parts[k]);
				return 0;
			}
		}
		toff = *io_tag_data_offset;
		scnr_foff = toff + scnr_off;

		/* 4. Allocate CE 'mod2' tag (custom_edition_model_part = 0x84 bytes) */
		{
			uint32_t m_foff = openforge_cb_buf_alloc(out, 0xE8u, 4u);
			uint32_t nodes_foff = openforge_cb_buf_alloc(out, 3u * 0x9Cu, 4u);
			uint32_t mkrs_foff = openforge_cb_buf_alloc(out, 0x40u, 4u);
			uint32_t minst_foff = openforge_cb_buf_alloc(out, 0x20u, 4u);
			uint32_t reg_foff = openforge_cb_buf_alloc(out, 0x4Cu, 4u);
			uint32_t perm_foff = openforge_cb_buf_alloc(out, 0x58u, 4u);
			uint32_t geom_foff = openforge_cb_buf_alloc(out, 0x30u, 4u);
			uint32_t prts_foff = openforge_cb_buf_alloc(out, (uint32_t)part_count * 0x84u, 4u);
			uint32_t shdr_foff = openforge_cb_buf_alloc(out, 5u * 0x20u, 4u);
			uint32_t h = 0xFFFFFFFFu, na = 0u;
			int32_t sh_ids[5];
			uint32_t sh_grps[5];

			if (!m_foff || !nodes_foff || !mkrs_foff || !minst_foff || !reg_foff || !perm_foff || !geom_foff || !prts_foff || !shdr_foff)
			{
				for (p = 0; p < part_count; p++) dn_free_part(&parts[p]);
				return 0;
			}
			memset(out->data + m_foff, 0, 0xE8u);
			memset(out->data + nodes_foff, 0, 3u * 0x9Cu);
			memset(out->data + mkrs_foff, 0, 0x40u);
			memset(out->data + minst_foff, 0, 0x20u);
			memset(out->data + reg_foff, 0, 0x4Cu);
			memset(out->data + perm_foff, 0, 0x58u);
			memset(out->data + geom_foff, 0, 0x30u);
			memset(out->data + prts_foff, 0, (size_t)part_count * 0x84u);
			memset(out->data + shdr_foff, 0, 5u * 0x20u);

			snprintf((char *)(out->data + nodes_foff + 0 * 0x9Cu), 32, "sky_root");
			dn_w16(out->data + nodes_foff + 0 * 0x9Cu + 0x20u, 0xFFFFu);
			dn_w16(out->data + nodes_foff + 0 * 0x9Cu + 0x22u, 1u);
			dn_w16(out->data + nodes_foff + 0 * 0x9Cu + 0x24u, 0xFFFFu);
			dn_wf32(out->data + nodes_foff + 0 * 0x9Cu + 0x40u, 1.0f);
			dn_write_ce_node_identity_inv(out->data + nodes_foff + 0 * 0x9Cu);
			snprintf((char *)(out->data + nodes_foff + 1 * 0x9Cu), 32, "sun_orbit");
			dn_w16(out->data + nodes_foff + 1 * 0x9Cu + 0x20u, 2u);
			dn_w16(out->data + nodes_foff + 1 * 0x9Cu + 0x22u, 0xFFFFu);
			dn_w16(out->data + nodes_foff + 1 * 0x9Cu + 0x24u, 0u);
			dn_wf32(out->data + nodes_foff + 1 * 0x9Cu + 0x40u, 1.0f);
			dn_write_ce_node_identity_inv(out->data + nodes_foff + 1 * 0x9Cu);
			snprintf((char *)(out->data + nodes_foff + 2 * 0x9Cu), 32, "star_dome");
			dn_w16(out->data + nodes_foff + 2 * 0x9Cu + 0x20u, 0xFFFFu);
			dn_w16(out->data + nodes_foff + 2 * 0x9Cu + 0x22u, 0xFFFFu);
			dn_w16(out->data + nodes_foff + 2 * 0x9Cu + 0x24u, 0u);
			dn_wf32(out->data + nodes_foff + 2 * 0x9Cu + 0x40u, 1.0f);
			dn_write_ce_node_identity_inv(out->data + nodes_foff + 2 * 0x9Cu);

			snprintf((char *)(out->data + mkrs_foff), 32, "sun_flare");
			dn_w32(out->data + mkrs_foff + 0x34u, 1u);
			dn_w32(out->data + mkrs_foff + 0x38u, tag_base + (minst_foff - toff));
			out->data[minst_foff + 0x02u] = 1u;
			dn_wf32(out->data + minst_foff + 0x04u, 86000.0f);
			dn_wf32(out->data + minst_foff + 0x1Cu, 1.0f);

			snprintf((char *)(out->data + reg_foff), 32, "default");
			dn_w32(out->data + reg_foff + 0x40u, 1u);
			dn_w32(out->data + reg_foff + 0x44u, tag_base + (perm_foff - toff));
			snprintf((char *)(out->data + perm_foff), 32, "default");

			for (p = 0; p < part_count; p++)
			{
				uint32_t pf = prts_foff + (uint32_t)p * 0x84u;
				dn_w16(out->data + pf + 0x04u, (uint16_t)parts[p].shader_index);
				out->data[pf + 0x06u] = (uint8_t)(p > 0 ? p - 1 : 0xFF);
				out->data[pf + 0x07u] = (uint8_t)(p + 1 < part_count ? p + 1 : 0xFF);
				dn_w16(out->data + pf + 0x08u, (uint16_t)parts[p].node_index);
				dn_w16(out->data + pf + 0x0Au, 0u);
				dn_wf32(out->data + pf + 0x0Cu, 1.0f);
				dn_w16(out->data + pf + 0x44u, 1u);
				dn_w32(out->data + pf + 0x48u, (uint32_t)(parts[p].index_count - 2));
				dn_w32(out->data + pf + 0x4Cu, part_irel[p]);
				dn_w16(out->data + pf + 0x54u, 4u);
				dn_w32(out->data + pf + 0x58u, (uint32_t)parts[p].vertex_count);
				dn_w32(out->data + pf + 0x64u, part_vrel[p]);
				dn_free_part(&parts[p]);
			}

			dn_w32(out->data + geom_foff + 0x24u, (uint32_t)part_count);
			dn_w32(out->data + geom_foff + 0x28u, tag_base + (prts_foff - toff));

			sh_ids[0] = sh_sky;    sh_grps[0] = 'schi';
			sh_ids[1] = sh_stars;  sh_grps[1] = 'schi';
			sh_ids[2] = sh_clouds; sh_grps[2] = 'schi';
			sh_ids[3] = sh_sun;    sh_grps[3] = 'schi';
			sh_ids[4] = sh_moon;   sh_grps[4] = 'schi';
			for (p = 0; p < 5; p++)
				dn_write_ce_tagref(out, toff, shdr_foff + (uint32_t)p * 0x20u, sh_grps[p], sh_ids[p]);

			dn_w32(out->data + m_foff + 0x04u, 0x0F0F1337u);
			dn_wf32(out->data + m_foff + 0x30u, 1.0f);
			dn_wf32(out->data + m_foff + 0x34u, 1.0f);
			dn_w32(out->data + m_foff + 0xACu, 1u);
			dn_w32(out->data + m_foff + 0xB0u, tag_base + (mkrs_foff - toff));
			dn_w32(out->data + m_foff + 0xB8u, 3u);
			dn_w32(out->data + m_foff + 0xBCu, tag_base + (nodes_foff - toff));
			dn_w32(out->data + m_foff + 0xC4u, 1u);
			dn_w32(out->data + m_foff + 0xC8u, tag_base + (reg_foff - toff));
			dn_w32(out->data + m_foff + 0xD0u, 1u);
			dn_w32(out->data + m_foff + 0xD4u, tag_base + (geom_foff - toff));
			dn_w32(out->data + m_foff + 0xDCu, 5u);
			dn_w32(out->data + m_foff + 0xE0u, tag_base + (shdr_foff - toff));

			mod_idx = openforge_cb_alloc_custom_tag(out, toff, scnr_off, 'mod2', 0xFFFFFFFFu, 0xFFFFFFFFu, DN_SKY_MOD_PATH, m_foff, &h, &na);
			if (mod_idx < 0) return 0;
		}

		/* 5. Allocate CE 'antr' tag */
		{
			uint32_t ag_foff = openforge_cb_buf_alloc(out, 0x80u, 4u);
			uint32_t an_foff = openforge_cb_buf_alloc(out, 3u * 0x40u, 4u);
			uint32_t a_foff = openforge_cb_buf_alloc(out, 0xB4u, 4u);
			uint32_t fd_foff = openforge_cb_buf_alloc(out, (uint32_t)OF_DN_ANIM_FRAMES * OF_DN_ANIM_FRAME_SIZE, 4u);
			uint32_t h = 0xFFFFFFFFu, na = 0u;
			if (!ag_foff || !an_foff || !a_foff || !fd_foff) return 0;
			memset(out->data + ag_foff, 0, 0x80u);
			memset(out->data + an_foff, 0, 3u * 0x40u);
			memset(out->data + a_foff, 0, 0xB4u);
			openforge_dn_build_orbit_antr_frames(dn, OF_DN_ANIM_FRAMES, out->data + fd_foff);

			snprintf((char *)(out->data + an_foff + 0 * 0x40u), 32, "sky_root");
			dn_w16(out->data + an_foff + 0 * 0x40u + 0x20u, 0xFFFFu);
			dn_w16(out->data + an_foff + 0 * 0x40u + 0x22u, 1u);
			dn_w16(out->data + an_foff + 0 * 0x40u + 0x24u, 0xFFFFu);
			snprintf((char *)(out->data + an_foff + 1 * 0x40u), 32, "sun_orbit");
			dn_w16(out->data + an_foff + 1 * 0x40u + 0x20u, 2u);
			dn_w16(out->data + an_foff + 1 * 0x40u + 0x22u, 0xFFFFu);
			dn_w16(out->data + an_foff + 1 * 0x40u + 0x24u, 0u);
			snprintf((char *)(out->data + an_foff + 2 * 0x40u), 32, "star_dome");
			dn_w16(out->data + an_foff + 2 * 0x40u + 0x20u, 0xFFFFu);
			dn_w16(out->data + an_foff + 2 * 0x40u + 0x22u, 0xFFFFu);
			dn_w16(out->data + an_foff + 2 * 0x40u + 0x24u, 0u);

			snprintf((char *)(out->data + a_foff), 32, "orbit");
			dn_w16(out->data + a_foff + 0x20u, 1u);
			dn_w16(out->data + a_foff + 0x22u, OF_DN_ANIM_FRAMES);
			dn_w16(out->data + a_foff + 0x24u, OF_DN_ANIM_FRAME_SIZE);
			dn_w32(out->data + a_foff + 0x28u, 0x0F0F1337u);
			dn_w16(out->data + a_foff + 0x2Cu, 3u);
			dn_w16(out->data + a_foff + 0x38u, 0xFFFFu);
			dn_w16(out->data + a_foff + 0x3Cu, 0xFFFFu);
			dn_w16(out->data + a_foff + 0x42u, 0xFFFFu);
			dn_w32(out->data + a_foff + 0x6Cu, 0x06u);
			dn_w32(out->data + a_foff + 0xA0u, (uint32_t)(OF_DN_ANIM_FRAMES * OF_DN_ANIM_FRAME_SIZE));
			dn_w32(out->data + a_foff + 0xACu, tag_base + (fd_foff - toff));

			dn_w32(out->data + ag_foff + 0x68u, 3u);
			dn_w32(out->data + ag_foff + 0x6Cu, tag_base + (an_foff - toff));
			dn_w32(out->data + ag_foff + 0x74u, 1u);
			dn_w32(out->data + ag_foff + 0x78u, tag_base + (a_foff - toff));

			antr_idx = openforge_cb_alloc_custom_tag(out, toff, scnr_off, 'antr', 0xFFFFFFFFu, 0xFFFFFFFFu, DN_SKY_ANTR_PATH, ag_foff, &h, &na);
			if (antr_idx < 0) return 0;
		}

		/* 6. Allocate CE 'sky ' tag & bind scenario->sky_references[0] */
		{
			uint32_t s_foff = openforge_cb_buf_alloc(out, 0xD0u, 4u);
			uint32_t sa_foff = openforge_cb_buf_alloc(out, 0x24u, 4u);
			uint32_t sl_foff = openforge_cb_buf_alloc(out, 0x74u, 4u);
			uint32_t h = 0xFFFFFFFFu, na = 0u;
			int32_t sref_cnt;
			uint32_t sref_va;
			if (!s_foff || !sa_foff || !sl_foff) return 0;
			memset(out->data + s_foff, 0, 0xD0u);
			memset(out->data + sa_foff, 0, 0x24u);
			memset(out->data + sl_foff, 0, 0x74u);
			openforge_cb_init_schema_null_refs(out, toff, 'sky ', s_foff);

			dn_write_ce_tagref(out, toff, s_foff + 0x00u, 'mod2', mod_idx);
			dn_write_ce_tagref(out, toff, s_foff + 0x10u, 'antr', antr_idx);
			{
				float fog_rgb[3], fog_d = 0.35f, fog_s = 25.0f, fog_o = 260.0f;
				if (!openforge_env_get_outdoor_fog_override(fog_rgb, &fog_d, &fog_s, &fog_o))
				{
					float rgb_a[3], rgb_b[3], da = 0.35f, db = 0.35f, sa = 25.0f, sb = 25.0f, oa = 260.0f, ob = 260.0f;
					openforge_dn_sample_fog(dn->palette, dn->start_time_hours, rgb_a, &da, &sa, &oa);
					openforge_dn_sample_fog(dn->palette, 19.5f, rgb_b, &db, &sb, &ob);
					fog_rgb[0] = 0.5f * (rgb_a[0] + rgb_b[0]);
					fog_rgb[1] = 0.5f * (rgb_a[1] + rgb_b[1]);
					fog_rgb[2] = 0.5f * (rgb_a[2] + rgb_b[2]);
					fog_d = 0.5f * (da + db);
					fog_s = 0.5f * (sa + sb);
					fog_o = 0.5f * (oa + ob);
				}
				dn_wf32(out->data + s_foff + 0x58u, fog_rgb[0]);
				dn_wf32(out->data + s_foff + 0x5Cu, fog_rgb[1]);
				dn_wf32(out->data + s_foff + 0x60u, fog_rgb[2]);
				dn_wf32(out->data + s_foff + 0x6Cu, fog_d);
				dn_wf32(out->data + s_foff + 0x70u, fog_s);
				dn_wf32(out->data + s_foff + 0x74u, fog_o);
			}

			dn_w16(out->data + sa_foff + 0x00u, 0u);
			dn_wf32(out->data + sa_foff + 0x04u, dn->cycle_period_sec);
			dn_w32(out->data + s_foff + 0xB8u, 1u);
			dn_w32(out->data + s_foff + 0xBCu, tag_base + (sa_foff - toff));

			if (orig_flare_idx >= 0)
			{
				dn_write_ce_tagref(out, toff, sl_foff + 0x00u, 'lens', orig_flare_idx);
				if (orig_flare_naddr) dn_w32(out->data + sl_foff + 0x04u, orig_flare_naddr);
			}
			else
			{
				dn_write_ce_tagref(out, toff, sl_foff + 0x00u, 'lens', -1);
			}
			snprintf((char *)(out->data + sl_foff + 0x10u), 32, "sun_flare");
			dn_w32(out->data + sl_foff + 0x4Cu, (dn->lighting_style == OF_DN_LIGHT_DARK_SUN_MOON) ? 0u : 1u);
			dn_wf32(out->data + sl_foff + 0x50u, 1.0f);
			dn_wf32(out->data + sl_foff + 0x54u, 0.94f);
			dn_wf32(out->data + sl_foff + 0x58u, 0.84f);
			dn_wf32(out->data + sl_foff + 0x5Cu, (dn->lighting_style == OF_DN_LIGHT_DARK_SUN_MOON) ? 0.0f : 1.0f);
			dn_wf32(out->data + sl_foff + 0x68u, 0.8f);
			dn_wf32(out->data + sl_foff + 0x6Cu, 0.9f);
			dn_w32(out->data + s_foff + 0xC4u, 1u);
			dn_w32(out->data + s_foff + 0xC8u, tag_base + (sl_foff - toff));

			sky_idx = openforge_cb_alloc_custom_tag(out, toff, scnr_off, 'sky ', 0xFFFFFFFFu, 0xFFFFFFFFu, DN_SKY_TAG_PATH, s_foff, &h, &na);
			if (sky_idx < 0) return 0;

			scnr_foff = toff + scnr_off;
			sref_cnt = (int32_t)dn_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, sky_references));
			sref_va = dn_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, sky_references) + 4u);
			if (sref_cnt == 0)
			{
				uint32_t r0 = openforge_cb_append_element(out, toff, scnr_foff, (uint32_t)offsetof(struct scenario, sky_references), 16u);
				if (r0) dn_write_ce_tagref(out, toff, r0, 'sky ', sky_idx);
			}
			else if (sref_va >= tag_base)
			{
				int32_t si;
				for (si = 0; si < sref_cnt; si++)
					dn_write_ce_tagref(out, toff, toff + (sref_va - tag_base) + (uint32_t)si * 16u, 'sky ', sky_idx);
			}
		}
	}
	else
	{
		uint32_t *pix_moon = (uint32_t *)malloc((size_t)(OF_DN_DISC_SZ * OF_DN_DISC_SZ) * 4u);
		int32_t moon_idx = -1, sh_moon = -1;
		if (pix_moon)
		{
			openforge_dn_build_moon_pixels(dn->palette, pix_moon);
			moon_idx = dn_bake_ce_bitmap(out, io_tag_data_offset, scnr_off, DN_MOON_BITM_PATH, OF_DN_DISC_SZ, OF_DN_DISC_SZ, pix_moon);
			free(pix_moon);
			if (moon_idx >= 0)
			{
				toff = *io_tag_data_offset;
				sh_moon = dn_bake_ce_schi(out, toff, scnr_off, DN_SHDR_MOON_PATH, 0, moon_idx, 1.0f, 0.0f, 0.0f, 0.0f, 2, -1, 1.0f, 0.0f, 0.0f);
			}
		}
		if (sh_moon >= 0)
		{
			rig_shdr_idx = sh_moon;
			rig_shdr_grp = 'schi';
		}
		else
		{
			rig_shdr_idx = dn_find_any_existing_shader(out, toff, &rig_shdr_grp);
		}
		if (rig_shdr_idx < 0)
		{
			uint32_t fallback_px[8 * 8];
			int32_t b_idx;
			memset(fallback_px, 0, sizeof(fallback_px));
			b_idx = dn_bake_ce_bitmap(out, io_tag_data_offset, scnr_off, DN_SUN_BITM_PATH, 8, 8, fallback_px);
			toff = *io_tag_data_offset;
			if (b_idx < 0) return 0;
			rig_shdr_idx = dn_bake_ce_schi(out, toff, scnr_off, DN_SHDR_SUN_PATH, 3, b_idx, 1.0f, 0.0f, 0.0f, 0.0f, 2, -1, 1.0f, 0.0f, 0.0f);
			rig_shdr_grp = 'schi';
			if (rig_shdr_idx < 0) return 0;
		}
		dn_bake_ce_keep_sky_animated(out, io_tag_data_offset, scnr_off, dn, sh_moon);
		toff = *io_tag_data_offset;
		scnr_foff = toff + scnr_off;
	}

	/* 7. Bake dedicated invisible orbiting 'sun_rig_mod2' + 'sun_rig_antr' + 'mach' + dual omni 'ligh' (Sun + Moon) */
	if (dn->lighting_style != OF_DN_LIGHT_SKY_ONLY && dn->dynamic_sun_light)
	{
		float cx = 0.0f, cy = 0.0f, min_z = 0.0f, max_z = 10.0f, span = 80.0f;
		float arm_radius, rig_z, light_radius, period, vel_per_tick, pwr_trans, pwr_vel, style_mult, start_h;
		int start_is_day;
		float sun_rgb[3], moon_rgb[3];
		struct dn_palette_def const *pd = &s_palettes[(dn->palette >= 0 && dn->palette < OF_DN_PALETTE_COUNT) ? dn->palette : 0];
		int32_t rig_mod_idx, rig_antr_idx, sun_l_idx, moon_l_idx, m_idx;
		uint32_t m_foff, att_foff, fn_foff, dg_cyc_foff, dg_pwr_foff, mp_foff;
		uint32_t h_m = 0xFFFFFFFFu, na_m = 0u;
		int16_t pal_idx;

		toff = *io_tag_data_offset;
		scnr_foff = toff + scnr_off;
		dn_read_bsp_bounds(out, toff, scnr_foff, &cx, &cy, &min_z, &max_z, &span);
		/* Keep sun_rig_mach strictly INSIDE the BSP so object_get_location() attaches lights to real clusters */
		{
			struct structure_bsp const *live_sbsp = global_structure_bsp_get();
			if (live_sbsp)
			{
				real_point3d anchor;
				if (dn_find_valid_bsp_point(live_sbsp, &anchor))
				{
					cx = anchor.x;
					cy = anchor.y;
					rig_z = anchor.z;
				}
				else
				{
					rig_z = min_z + (max_z - min_z) * 0.45f;
				}
			}
			else
			{
				rig_z = min_z + (max_z - min_z) * 0.45f;
			}
		}
		{
			float clear_up = max_z - rig_z;
			float vert_arm = dn_clampf(clear_up * 0.80f, 10.0f, 45.0f);
			float horiz_arm = dn_clampf(span * 0.36f, 14.0f, 48.0f);
			arm_radius = (vert_arm < horiz_arm) ? vert_arm : horiz_arm;
		}
		/* Keep radius < 1000.0 so OpenCE Modern Shadows accepts all orbiting lights in select_lights() */
		light_radius = dn_clampf(span * 3.8f, 380.0f, 920.0f);
		period = dn_clampf(dn->cycle_period_sec, OF_DN_MIN_PERIOD_SEC, OF_DN_MAX_PERIOD_SEC);
		vel_per_tick = 1.0f / (period * 30.0f);
		pwr_trans = period * 0.12f;
		pwr_vel = 1.0f / (pwr_trans * 30.0f);
		style_mult = (dn->lighting_style == OF_DN_LIGHT_TWILIGHT_BALANCED) ? 0.55f : 1.0f;
		start_h = dn_wrap_hour(dn->start_time_hours);
		start_is_day = (start_h >= 6.0f && start_h < 18.0f) ? 1 : 0;

		sun_rgb[0] = 1.00f * dn->dynamic_light_intensity * style_mult;
		sun_rgb[1] = 0.95f * dn->dynamic_light_intensity * style_mult;
		sun_rgb[2] = 0.84f * dn->dynamic_light_intensity * style_mult;
		moon_rgb[0] = pd->moon_rgb[0] * dn->dynamic_light_intensity * style_mult * 0.45f;
		moon_rgb[1] = pd->moon_rgb[1] * dn->dynamic_light_intensity * style_mult * 0.45f;
		moon_rgb[2] = pd->moon_rgb[2] * dn->dynamic_light_intensity * style_mult * 0.45f;

		rig_mod_idx = dn_bake_ce_sun_rig_mod2(out, io_tag_data_offset, scnr_off, arm_radius, rig_shdr_idx, rig_shdr_grp);
		if (rig_mod_idx < 0)
			return 0;

		toff = *io_tag_data_offset;
		rig_antr_idx = dn_bake_ce_sun_rig_antr(out, toff, scnr_off, dn);
		if (rig_antr_idx < 0)
			return 0;

		{
			int use_sun_boost = (dn->lighting_style == OF_DN_LIGHT_DARK_SUN_MOON) ? 1 : 0;
			int32_t boost_l_idx = -1;
			uint32_t att_cnt = use_sun_boost ? 3u : 2u;

			sun_l_idx = dn_bake_ce_omni_light(out, toff, scnr_off, DN_RIG_LIGHT_PATH, light_radius, sun_rgb,
				keep_sky ? orig_flare_idx : -1, orig_flare_naddr, 0u);
			moon_l_idx = dn_bake_ce_omni_light(out, toff, scnr_off, DN_RIG_MOON_LIGHT_PATH, light_radius, moon_rgb,
				-1, 0u, 0u);
			if (use_sun_boost)
			{
				float boost_rgb[3];
				boost_rgb[0] = 0.88f * dn->dynamic_light_intensity;
				boost_rgb[1] = 0.80f * dn->dynamic_light_intensity;
				boost_rgb[2] = 0.66f * dn->dynamic_light_intensity;
				boost_l_idx = dn_bake_ce_omni_light(out, toff, scnr_off, DN_RIG_BOOST_LIGHT_PATH, light_radius, boost_rgb,
					-1, 0u, 0x0002u /* _light_definition_no_specular_bit */);
			}
			if (sun_l_idx < 0 || moon_l_idx < 0 || (use_sun_boost && boost_l_idx < 0))
				return 0;

			m_foff = openforge_cb_buf_alloc(out, 0x324u, 4u);
			att_foff = openforge_cb_buf_alloc(out, att_cnt * 0x48u, 4u);
			fn_foff = openforge_cb_buf_alloc(out, 2u * 0x168u, 4u);
			if (!m_foff || !att_foff || !fn_foff)
				return 0;

			memset(out->data + m_foff, 0, 0x324u);
			memset(out->data + att_foff, 0, (size_t)att_cnt * 0x48u);
			memset(out->data + fn_foff, 0, 2u * 0x168u);
			openforge_cb_init_schema_null_refs(out, toff, 'mach', m_foff);

			dn_w16(out->data + m_foff + (uint32_t)offsetof(struct machine_definition, object.type), 7u);
			dn_wf32(out->data + m_foff + (uint32_t)offsetof(struct machine_definition, object.bounding_radius), arm_radius + 30.0f);
			dn_wf32(out->data + m_foff + (uint32_t)offsetof(struct machine_definition, object.render_bounding_radius), arm_radius + 30.0f);
			dn_write_ce_tagref(out, toff, m_foff + (uint32_t)offsetof(struct machine_definition, object.model), 'mod2', rig_mod_idx);
			dn_write_ce_tagref(out, toff, m_foff + (uint32_t)offsetof(struct machine_definition, object.animation_graph), 'antr', rig_antr_idx);

			/* Object Function A-out (Sun): 1.0 * A-in (device.power) */
			{
				uint32_t f0 = fn_foff + 0u;
				dn_w32(out->data + f0 + (uint32_t)offsetof(struct object_function_definition, flags), 0u);
				dn_wf32(out->data + f0 + (uint32_t)offsetof(struct object_function_definition, period), 1.0f);
				dn_w16(out->data + f0 + (uint32_t)offsetof(struct object_function_definition, function_type), 0u); /* one */
				dn_w16(out->data + f0 + (uint32_t)offsetof(struct object_function_definition, scale_function_by_function_index), 1u); /* A-in */
				dn_w16(out->data + f0 + (uint32_t)offsetof(struct object_function_definition, map_result_to_transition_function), 0u); /* linear */
				dn_w16(out->data + f0 + (uint32_t)offsetof(struct object_function_definition, bounds_mode), 0u);
				dn_wf32(out->data + f0 + (uint32_t)offsetof(struct object_function_definition, lower_bound), 0.0f);
				dn_wf32(out->data + f0 + (uint32_t)offsetof(struct object_function_definition, upper_bound), 1.0f);
				dn_w16(out->data + f0 + (uint32_t)offsetof(struct object_function_definition, turn_off_with_function_index), 0xFFFFu);
				dn_wf32(out->data + f0 + (uint32_t)offsetof(struct object_function_definition, scale_by), 1.0f);
				dn_wf32(out->data + f0 + (uint32_t)offsetof(struct object_function_definition, runtime_one_over_period), 1.0f);
			}
			/* Object Function B-out (Moon): 1.0 - (1.0 * A-in) */
			{
				uint32_t f1 = fn_foff + 0x168u;
				dn_w32(out->data + f1 + (uint32_t)offsetof(struct object_function_definition, flags), 1u); /* invert */
				dn_wf32(out->data + f1 + (uint32_t)offsetof(struct object_function_definition, period), 1.0f);
				dn_w16(out->data + f1 + (uint32_t)offsetof(struct object_function_definition, function_type), 0u); /* one */
				dn_w16(out->data + f1 + (uint32_t)offsetof(struct object_function_definition, scale_function_by_function_index), 1u); /* A-in */
				dn_w16(out->data + f1 + (uint32_t)offsetof(struct object_function_definition, map_result_to_transition_function), 0u); /* linear */
				dn_w16(out->data + f1 + (uint32_t)offsetof(struct object_function_definition, bounds_mode), 0u);
				dn_wf32(out->data + f1 + (uint32_t)offsetof(struct object_function_definition, lower_bound), 0.0f);
				dn_wf32(out->data + f1 + (uint32_t)offsetof(struct object_function_definition, upper_bound), 1.0f);
				dn_w16(out->data + f1 + (uint32_t)offsetof(struct object_function_definition, turn_off_with_function_index), 0xFFFFu);
				dn_wf32(out->data + f1 + (uint32_t)offsetof(struct object_function_definition, scale_by), 1.0f);
				dn_wf32(out->data + f1 + (uint32_t)offsetof(struct object_function_definition, runtime_one_over_period), 1.0f);
			}
			dn_w32(out->data + m_foff + (uint32_t)offsetof(struct machine_definition, object.functions), 2u);
			dn_w32(out->data + m_foff + (uint32_t)offsetof(struct machine_definition, object.functions) + 4u, tag_base + (fn_foff - toff));

			/* Attachment 0: sun_light (A-out); Attachment 1: moon_light (B-out); Attachment 2: sun_light_boost (A-out) */
			dn_write_ce_tagref(out, toff, att_foff + 0x00u, 'ligh', sun_l_idx);
			snprintf((char *)(out->data + att_foff + 0x10u), 32, "sun_light");
			dn_w16(out->data + att_foff + 0x30u, 1u);
			dn_write_ce_tagref(out, toff, att_foff + 0x48u + 0x00u, 'ligh', moon_l_idx);
			snprintf((char *)(out->data + att_foff + 0x48u + 0x10u), 32, "moon_light");
			dn_w16(out->data + att_foff + 0x48u + 0x30u, 2u);
			if (use_sun_boost)
			{
				dn_write_ce_tagref(out, toff, att_foff + 0x90u + 0x00u, 'ligh', boost_l_idx);
				snprintf((char *)(out->data + att_foff + 0x90u + 0x10u), 32, "sun_light");
				dn_w16(out->data + att_foff + 0x90u + 0x30u, 1u);
			}
			dn_w32(out->data + m_foff + (uint32_t)offsetof(struct machine_definition, object.attachments), att_cnt);
			dn_w32(out->data + m_foff + (uint32_t)offsetof(struct machine_definition, object.attachments) + 4u, tag_base + (att_foff - toff));
		}

		dn_w32(out->data + m_foff + (uint32_t)offsetof(struct machine_definition, device.flags), 1u); /* _device_position_loops_bit */
		dn_wf32(out->data + m_foff + (uint32_t)offsetof(struct machine_definition, device.power_transition_time), pwr_trans);
		dn_wf32(out->data + m_foff + (uint32_t)offsetof(struct machine_definition, device.powered_position_transition_time), period);
		dn_wf32(out->data + m_foff + (uint32_t)offsetof(struct machine_definition, device.depowered_position_transition_time), period);
		dn_w16(out->data + m_foff + (uint32_t)offsetof(struct machine_definition, device.function_modes), 1u); /* _device_function_power -> A-in */
		dn_wf32(out->data + m_foff + (uint32_t)offsetof(struct machine_definition, device.runtime_maximum_power_acceleration), 1.0f);
		dn_wf32(out->data + m_foff + (uint32_t)offsetof(struct machine_definition, device.runtime_maximum_power_velocity), pwr_vel);
		dn_wf32(out->data + m_foff + (uint32_t)offsetof(struct machine_definition, device.runtime_maximum_depowered_position_acceleration), 1.0f);
		dn_wf32(out->data + m_foff + (uint32_t)offsetof(struct machine_definition, device.runtime_maximum_depowered_position_velocity), vel_per_tick);
		dn_wf32(out->data + m_foff + (uint32_t)offsetof(struct machine_definition, device.runtime_maximum_powered_position_acceleration), 1.0f);
		dn_wf32(out->data + m_foff + (uint32_t)offsetof(struct machine_definition, device.runtime_maximum_powered_position_velocity), vel_per_tick);
		dn_w16(out->data + m_foff + (uint32_t)offsetof(struct machine_definition, machine.type), 2u); /* _machine_type_platform */
		m_idx = openforge_cb_alloc_custom_tag(out, toff, scnr_off, 'mach', 'devi', 'obje', DN_RIG_MACH_PATH, m_foff, &h_m, &na_m);
		if (m_idx < 0)
			return 0;

		scnr_foff = toff + scnr_off;
		dg_cyc_foff = openforge_cb_append_element(out, toff, scnr_foff, (uint32_t)offsetof(struct scenario, device_groups), 0x34u);
		if (dg_cyc_foff)
		{
			memset(out->data + dg_cyc_foff, 0, 0x34u);
			snprintf((char *)(out->data + dg_cyc_foff), 32, "of_dn_cycle_grp");
			dn_wf32(out->data + dg_cyc_foff + 0x20u, 1.0f);
		}
		dg_pwr_foff = openforge_cb_append_element(out, toff, scnr_foff, (uint32_t)offsetof(struct scenario, device_groups), 0x34u);
		if (dg_pwr_foff)
		{
			memset(out->data + dg_pwr_foff, 0, 0x34u);
			snprintf((char *)(out->data + dg_pwr_foff), 32, "of_dn_sun_pwr_grp");
			dn_wf32(out->data + dg_pwr_foff + 0x20u, start_is_day ? 1.0f : 0.0f);
		}

		pal_idx = openforge_cb_ensure_palette_ex(out, toff, scnr_foff, (uint32_t)offsetof(struct scenario, machine_palette), 48u, m_idx);
		mp_foff = openforge_cb_append_element(out, toff, scnr_foff, (uint32_t)offsetof(struct scenario, machines), 64u);
		if (pal_idx >= 0 && mp_foff)
		{
			int32_t dg_cnt = (int32_t)dn_r32(out->data + scnr_foff + (uint32_t)offsetof(struct scenario, device_groups));
			memset(out->data + mp_foff, 0, 64u);
			dn_w16(out->data + mp_foff + 0x00u, (uint16_t)pal_idx);
			dn_w16(out->data + mp_foff + 0x02u, 0xFFFFu);
			dn_wf32(out->data + mp_foff + 0x08u, cx);
			dn_wf32(out->data + mp_foff + 0x0Cu, cy);
			dn_wf32(out->data + mp_foff + 0x10u, rig_z);
			dn_w16(out->data + mp_foff + 0x28u, (uint16_t)(dg_cnt >= 2 ? dg_cnt - 1 : 0xFFFF)); /* power_group -> of_dn_sun_pwr_grp */
			dn_w16(out->data + mp_foff + 0x2Au, (uint16_t)(dg_cnt >= 2 ? dg_cnt - 2 : (dg_cnt > 0 ? dg_cnt - 1 : 0xFFFF))); /* pos_group -> of_dn_cycle_grp */
			dn_w32(out->data + mp_foff + 0x2Cu, 0x10u); /* _scenario_device_not_usable_bit */
			out->data[mp_foff + 0x30u] = 0x01u;         /* _machine_does_not_operate_automatically_bit */
		}
	}

	return 1;
}
