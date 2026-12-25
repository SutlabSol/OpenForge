/*
 * OPENFORGE_LIGHTMAP_GPU.C
 *
 * OpenGL 4.5 Compute Shader lightmapper for OpenForge.
 * Evaluates persistent BVH2 visibility, sky indoor/outdoor radiosity, soft
 * directional shadows, dynamic bake lights, edge-aware bilateral denoising,
 * and UV gutter dilation on the GPU, then restores d3d8_gl state cleanly.
 */

#include "openforge_lightmap_gpu.h"

#include <SDL3/SDL.h>
#include "xgpu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

double openforge_lightmap_gpu_now_ms(void)
{
	uint64_t freq = SDL_GetPerformanceFrequency();
	uint64_t now = SDL_GetPerformanceCounter();
	if (freq == 0)
		return 0.0;
	return ((double)now * 1000.0) / (double)freq;
}

#ifdef HALO_GLES

int openforge_lightmap_gpu_available(void) { return 0; }
int openforge_lightmap_gpu_has_scene(uint64_t geom_hash) { (void)geom_hash; return 0; }
int openforge_lightmap_gpu_upload_scene(uint64_t h, struct of_bvh_tri const *t, int tc, struct of_bvh_node const *n, int nc)
{ (void)h; (void)t; (void)tc; (void)n; (void)nc; return 0; }
int openforge_lightmap_gpu_has_page_gbuffer(long bsp, int p, int w, int h)
{ (void)bsp; (void)p; (void)w; (void)h; return 0; }
int openforge_lightmap_gpu_upload_page_gbuffer(long bsp, int p, int w, int h, float const *pc, float const *nr, float const *og)
{ (void)bsp; (void)p; (void)w; (void)h; (void)pc; (void)nr; (void)og; return 0; }
int openforge_lightmap_gpu_rebake_page(int p, struct of_gpu_bake_params const *pa, uint8_t *out)
{ (void)p; (void)pa; (void)out; return 0; }
void openforge_lightmap_gpu_level_reset(void) {}
void openforge_lightmap_gpu_shutdown(void) {}

#else /* Desktop OpenGL 4.5 Core */

#ifndef GL_COMPUTE_SHADER
#define GL_COMPUTE_SHADER 0x91B9
#endif
#ifndef GL_SHADER_STORAGE_BUFFER
#define GL_SHADER_STORAGE_BUFFER 0x90D2
#endif
#ifndef GL_SHADER_STORAGE_BARRIER_BIT
#define GL_SHADER_STORAGE_BARRIER_BIT 0x00002000u
#endif
#ifndef GL_BUFFER_UPDATE_BARRIER_BIT
#define GL_BUFFER_UPDATE_BARRIER_BIT 0x00000200u
#endif

typedef void (APIENTRY *of_pfn_glDispatchCompute)(GLuint num_groups_x, GLuint num_groups_y, GLuint num_groups_z);
typedef void (APIENTRY *of_pfn_glGetBufferSubData)(GLenum target, GLintptr offset, GLsizeiptr size, void *data);
typedef void (APIENTRY *of_pfn_glUniform3f)(GLint location, GLfloat v0, GLfloat v1, GLfloat v2);

static of_pfn_glDispatchCompute s_glDispatchCompute = NULL;
static of_pfn_glGetBufferSubData s_glGetBufferSubData = NULL;
static of_pfn_glUniform3f s_glUniform3f = NULL;
static int s_procs_checked = 0;
static int s_gpu_init_tried = 0;
static int s_gpu_ready = 0;
static int s_gpu_failed = 0;

static GLuint s_prog_rad = 0;
static GLuint s_prog_denoise = 0;
static GLuint s_prog_dilate = 0;
static GLuint s_prog_pack = 0;

static GLuint s_scene_tri_ssbo = 0;
static GLuint s_scene_bvh_ssbo = 0;
static uint64_t s_scene_hash = 0;
static int s_scene_valid = 0;

static GLuint s_params_ssbo = 0;
static GLuint s_ping_ssbo = 0;
static GLuint s_pong_ssbo = 0;
static GLuint s_out_u32_ssbo = 0;
static size_t s_scratch_pixels = 0;

static struct
{
	int valid;
	long bsp_idx;
	int w;
	int h;
	GLuint pos_ssbo;
	GLuint nrm_ssbo;
	GLuint orig_ssbo;
} s_pages[OF_GPU_LM_MAX_PAGES];

static char const *const s_cs_radiosity_src[] = {
"#version 430 core\n"
"layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;\n"
"layout(std430, binding = 0) readonly buffer PosBuf { vec4 b_pos[]; };\n"
"layout(std430, binding = 1) readonly buffer NrmBuf { vec4 b_nrm[]; };\n"
"layout(std430, binding = 2) readonly buffer OrigBuf { vec4 b_orig[]; };\n"
"struct GpuNode { vec4 m0; vec4 m1; };\n"
"struct GpuTri  { vec4 v0; vec4 e1; vec4 e2; };\n"
"struct SkyLight { vec4 dir_ang; vec4 col_pow; vec4 flags_dist; };\n"
"struct BakeLight { vec4 pos_rad; vec4 dir_cone; vec4 col_int; vec4 meta; };\n"
"layout(std430, binding = 3) readonly buffer BvhBuf { GpuNode b_nodes[]; };\n"
"layout(std430, binding = 4) readonly buffer TriBuf { GpuTri  b_tris[]; };\n"
"layout(std430, binding = 5) readonly buffer ParamsBuf {\n"
"  vec4 indoor_ambient; vec4 outdoor_ambient; vec4 sky_top; vec4 sky_ground;\n"
"  vec4 sun_dir_int; vec4 sun_color_blend; vec4 scalars0; vec4 counts0; vec4 post0;\n"
"  SkyLight sky_lights[8]; BakeLight bake_lights[64];\n"
"} P;\n"
"layout(std430, binding = 6) writeonly buffer OutBuf { vec4 b_out[]; };\n",

"float box_tnear(vec3 bmin, vec3 bmax, vec3 ro, vec3 inv_d, float tmax) {\n"
"  vec3 t0 = (bmin - ro) * inv_d;\n"
"  vec3 t1 = (bmax - ro) * inv_d;\n"
"  vec3 tn = min(t0, t1);\n"
"  vec3 tx = max(t0, t1);\n"
"  float tmin = max(max(tn.x, tn.y), tn.z);\n"
"  float tmxx = min(min(tx.x, tx.y), tx.z);\n"
"  return (tmxx >= max(tmin, 0.0) && tmin <= tmax && tmxx >= 0.0) ? max(tmin, 0.0) : 1.0e30;\n"
"}\n"
"bool tri_hit_t(int idx, vec3 ro, vec3 rd, float tmin, float tmax, out float out_t) {\n"
"  vec3 e1 = b_tris[idx].e1.xyz;\n"
"  vec3 e2 = b_tris[idx].e2.xyz;\n"
"  vec3 pvec = cross(rd, e2);\n"
"  float det = dot(e1, pvec);\n"
"  if (abs(det) < 1.0e-7) return false;\n"
"  float inv_det = 1.0 / det;\n"
"  vec3 tvec = ro - b_tris[idx].v0.xyz;\n"
"  float u = dot(tvec, pvec) * inv_det;\n"
"  if (u < 0.0 || u > 1.0) return false;\n"
"  vec3 qvec = cross(tvec, e1);\n"
"  float v = dot(rd, qvec) * inv_det;\n"
"  if (v < 0.0 || (u + v) > 1.0) return false;\n"
"  float t = dot(e2, qvec) * inv_det;\n"
"  if (t >= tmin && t <= tmax) { out_t = t; return true; }\n"
"  return false;\n"
"}\n"
"bool tri_hit(int idx, vec3 ro, vec3 rd, float tmin, float tmax) {\n"
"  float ht;\n"
"  return tri_hit_t(idx, ro, rd, tmin, tmax, ht);\n"
"}\n",

"bool bvh_occluded(vec3 ro, vec3 rd, float tmin, float tmax) {\n"
"  int ncnt = b_nodes.length();\n"
"  int tcnt = b_tris.length();\n"
"  if (ncnt <= 0 || tcnt <= 0) return false;\n"
"  vec3 inv_d = vec3(\n"
"    abs(rd.x) > 1.0e-7 ? 1.0 / rd.x : (rd.x < 0.0 ? -1.0e7 : 1.0e7),\n"
"    abs(rd.y) > 1.0e-7 ? 1.0 / rd.y : (rd.y < 0.0 ? -1.0e7 : 1.0e7),\n"
"    abs(rd.z) > 1.0e-7 ? 1.0 / rd.z : (rd.z < 0.0 ? -1.0e7 : 1.0e7));\n"
"  if (box_tnear(b_nodes[0].m0.xyz, b_nodes[0].m1.xyz, ro, inv_d, tmax) > 1.0e29) return false;\n"
"  int stk[48]; int sp = 0; stk[sp++] = 0;\n"
"  while (sp > 0) {\n"
"    int ni = stk[--sp];\n"
"    if (ni < 0 || ni >= ncnt) continue;\n"
"    vec4 m0 = b_nodes[ni].m0; vec4 m1 = b_nodes[ni].m1;\n"
"    int cnt = floatBitsToInt(m1.w); int lf = floatBitsToInt(m0.w);\n"
"    if (cnt > 0) {\n"
"      for (int k = 0; k < cnt; k++) { int ti = lf + k; if (ti >= 0 && ti < tcnt && tri_hit(ti, ro, rd, tmin, tmax)) return true; }\n"
"    } else {\n"
"      int c0 = lf; int c1 = lf + 1;\n"
"      float d0 = (c0 >= 0 && c0 < ncnt) ? box_tnear(b_nodes[c0].m0.xyz, b_nodes[c0].m1.xyz, ro, inv_d, tmax) : 1.0e30;\n"
"      float d1 = (c1 >= 0 && c1 < ncnt) ? box_tnear(b_nodes[c1].m0.xyz, b_nodes[c1].m1.xyz, ro, inv_d, tmax) : 1.0e30;\n"
"      if (d0 < 1.0e29 && d1 < 1.0e29) {\n"
"        if (sp + 2 <= 48) { if (d0 < d1) { stk[sp++] = c1; stk[sp++] = c0; } else { stk[sp++] = c0; stk[sp++] = c1; } }\n"
"      } else if (d0 < 1.0e29) { if (sp < 48) stk[sp++] = c0; }\n"
"      else if (d1 < 1.0e29) { if (sp < 48) stk[sp++] = c1; }\n"
"    }\n"
"  }\n"
"  return false;\n"
"}\n"
"bool bvh_closest_hit(vec3 ro, vec3 rd, float tmin, float tmax, out float out_t, out int out_tri) {\n"
"  out_t = tmax; out_tri = -1;\n"
"  int ncnt = b_nodes.length(); int tcnt = b_tris.length();\n"
"  if (ncnt <= 0 || tcnt <= 0) return false;\n"
"  vec3 inv_d = vec3(\n"
"    abs(rd.x) > 1.0e-7 ? 1.0 / rd.x : (rd.x < 0.0 ? -1.0e7 : 1.0e7),\n"
"    abs(rd.y) > 1.0e-7 ? 1.0 / rd.y : (rd.y < 0.0 ? -1.0e7 : 1.0e7),\n"
"    abs(rd.z) > 1.0e-7 ? 1.0 / rd.z : (rd.z < 0.0 ? -1.0e7 : 1.0e7));\n"
"  if (box_tnear(b_nodes[0].m0.xyz, b_nodes[0].m1.xyz, ro, inv_d, out_t) > 1.0e29) return false;\n"
"  int stk[48]; int sp = 0; stk[sp++] = 0;\n"
"  while (sp > 0) {\n"
"    int ni = stk[--sp];\n"
"    if (ni < 0 || ni >= ncnt) continue;\n"
"    vec4 m0 = b_nodes[ni].m0; vec4 m1 = b_nodes[ni].m1;\n"
"    int cnt = floatBitsToInt(m1.w); int lf = floatBitsToInt(m0.w);\n"
"    if (cnt > 0) {\n"
"      for (int k = 0; k < cnt; k++) {\n"
"        int ti = lf + k; float ht;\n"
"        if (ti >= 0 && ti < tcnt && tri_hit_t(ti, ro, rd, tmin, out_t, ht)) { out_t = ht; out_tri = ti; }\n"
"      }\n"
"    } else {\n"
"      int c0 = lf; int c1 = lf + 1;\n"
"      float d0 = (c0 >= 0 && c0 < ncnt) ? box_tnear(b_nodes[c0].m0.xyz, b_nodes[c0].m1.xyz, ro, inv_d, out_t) : 1.0e30;\n"
"      float d1 = (c1 >= 0 && c1 < ncnt) ? box_tnear(b_nodes[c1].m0.xyz, b_nodes[c1].m1.xyz, ro, inv_d, out_t) : 1.0e30;\n"
"      if (d0 < out_t && d1 < out_t) {\n"
"        if (sp + 2 <= 48) { if (d0 < d1) { stk[sp++] = c1; stk[sp++] = c0; } else { stk[sp++] = c0; stk[sp++] = c1; } }\n"
"      } else if (d0 < out_t) { if (sp < 48) stk[sp++] = c0; }\n"
"      else if (d1 < out_t) { if (sp < 48) stk[sp++] = c1; }\n"
"    }\n"
"  }\n"
"  return (out_tri >= 0);\n"
"}\n"
"vec3 soft_knee(vec3 x) {\n"
"  vec3 xc = max(x, vec3(0.0));\n"
"  vec3 over = max(xc - vec3(0.72), vec3(0.0));\n"
"  vec3 knee = vec3(0.72) + vec3(0.28) * (over / (vec3(0.28) + over));\n"
"  return mix(xc, knee, step(vec3(0.72), xc));\n"
"}\n"
"vec3 safe_norm_fb(vec3 v, vec3 fb) {\n"
"  float l = length(v);\n"
"  return (l > 1.0e-5) ? (v / l) : fb;\n"
"}\n"
"vec3 safe_norm(vec3 v) { return safe_norm_fb(v, vec3(0.0, 0.0, 1.0)); }\n"
"void ortho_basis(vec3 d, out vec3 u, out vec3 v) {\n"
"  vec3 r = (abs(d.z) < 0.9) ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);\n"
"  u = safe_norm(cross(r, d)); v = cross(d, u);\n"
"}\n",

"void main() {\n"
"  int w = int(P.post0.z + 0.5); int h = int(P.post0.w + 0.5);\n"
"  int px = int(gl_GlobalInvocationID.x); int py = int(gl_GlobalInvocationID.y);\n"
"  if (px >= w || py >= h) return;\n"
"  int idx = py * w + px;\n"
"  vec4 pc = b_pos[idx];\n"
"  if (pc.w < 0.5) { b_out[idx] = vec4(0.0); return; }\n"
"  bool is_indoor = (pc.w > 1.5);\n"
"  vec3 pos = pc.xyz;\n"
"  vec3 N = safe_norm(b_nrm[idx].xyz);\n"
"  vec3 orig = b_orig[idx].rgb;\n"
"  int q = clamp(int(P.counts0.x + 0.5), 0, 2);\n"
"  bool use_rays = (P.counts0.y > 0.5);\n"
"  float sky_ao_str = clamp(P.scalars0.y, 0.0, 1.0);\n"
"  float keep_lamps = clamp(P.scalars0.z, 0.0, 1.0);\n"
"  float bounce_str = clamp(P.scalars0.x, 0.0, 1.0);\n"
"  bool use_sky_rad = (P.scalars0.w > 0.5);\n"
"  vec3 sdir = safe_norm(P.sun_dir_int.xyz);\n"
"  float sun_ndotl = dot(N, sdir);\n"
"  vec3 ro_ao = pos + N * 0.035;\n"
"  float sun_bias = 0.03 + 0.04 * (1.0 - clamp(sun_ndotl, 0.0, 1.0));\n"
"  vec3 ro_sun = pos + N * sun_bias;\n"
"  float rot = fract(52.9829189 * fract(0.06711056 * float(px) + 0.00583715 * float(py))) * 6.2831853;\n"
"  int bl_cnt = clamp(int(P.counts0.w + 0.5), 0, 64);\n"
"  vec3 pri_dir = sdir; vec3 pri_col = P.sun_color_blend.rgb * P.sun_dir_int.w;\n"
"  if (use_sky_rad && int(P.counts0.z + 0.5) > 0) {\n"
"    pri_dir = safe_norm(P.sky_lights[0].dir_ang.xyz);\n"
"    pri_col = P.sky_lights[0].col_pow.rgb * P.sky_lights[0].col_pow.w;\n"
"  }\n",

"  float sky_vis = 1.0;\n"
"  vec3 gi_bounce = vec3(0.0);\n"
"  vec3 gi_emissive = vec3(0.0);\n"
"  if (use_rays && (sky_ao_str > 0.01 || keep_lamps > 0.01 || bounce_str > 0.01)) {\n"
"    vec3 nu, nv; ortho_basis(N, nu, nv);\n"
"    int n_ao = (q == 2) ? 24 : ((q == 1) ? 12 : 6);\n"
"    float reach = (q == 2) ? 44.0 : ((q == 1) ? 30.0 : 20.0);\n"
"    int open_cnt = 0;\n"
"    for (int ai = 0; ai < n_ao; ai++) {\n"
"      float f = (float(ai) + 0.5) / float(n_ao);\n"
"      float ang = float(ai) * 2.39996323 + rot;\n"
"      float z = clamp(0.18 + 0.80 * f, 0.15, 0.995);\n"
"      float r = sqrt(max(0.0, 1.0 - z * z));\n"
"      vec3 rd = normalize(N * z + nu * (cos(ang) * r) + nv * (sin(ang) * r));\n"
"      float ht; int htri;\n"
"      if (!bvh_closest_hit(ro_ao, rd, 0.02, reach, ht, htri)) {\n"
"        open_cnt++;\n"
"      } else {\n"
"        vec3 tc = vec3(b_tris[htri].v0.w, b_tris[htri].e1.w, b_tris[htri].e2.w);\n"
"        if (tc.r < 0.0 || tc.g < 0.0 || tc.b < 0.0) {\n"
"          gi_emissive += max(vec3(0.0), -tc) * (1.0 / (1.0 + 0.02 * ht * ht));\n"
"        } else if (bounce_str > 0.01) {\n"
"          vec3 albedo = (dot(tc, tc) > 0.0001) ? tc : vec3(0.45, 0.44, 0.42);\n"
"          vec3 hit_p = ro_ao + rd * ht;\n"
"          vec3 hit_n = safe_norm(cross(b_tris[htri].e1.xyz, b_tris[htri].e2.xyz));\n"
"          if (dot(hit_n, rd) > 0.0) hit_n = -hit_n;\n"
"          vec3 amb_fill = use_sky_rad ? (P.outdoor_ambient.rgb * P.outdoor_ambient.w * 0.45) : (P.sky_ground.rgb * 0.45);\n"
"          vec3 h_irr = amb_fill;\n"
"          float g_ndl = max(0.0, dot(hit_n, pri_dir));\n"
"          if (g_ndl > 0.0 && dot(pri_col, pri_col) > 0.0001) {\n"
"            bool g_occ = (q >= 1) ? bvh_occluded(hit_p + hit_n * 0.04, pri_dir, 0.02, 300.0) : false;\n"
"            if (!g_occ) h_irr += pri_col * g_ndl;\n"
"          }\n"
"          for (int bli = 0; bli < bl_cnt; bli++) {\n"
"            int bt = int(P.bake_lights[bli].meta.x + 0.5);\n"
"            if (bt == 2 || P.bake_lights[bli].col_int.w <= 0.001) continue;\n"
"            vec3 b_to = P.bake_lights[bli].pos_rad.xyz - hit_p;\n"
"            float br = P.bake_lights[bli].pos_rad.w;\n"
"            float bd2 = dot(b_to, b_to);\n"
"            if (br <= 0.05 || bd2 >= br * br) continue;\n"
"            vec3 b_dir = b_to / max(sqrt(bd2), 0.0001);\n"
"            float b_ndl = max(0.0, dot(hit_n, b_dir));\n"
"            if (b_ndl <= 0.0) continue;\n"
"            float bqf = 1.0 - (bd2 / (br * br));\n"
"            float ba = bqf * bqf * (1.0 / (1.0 + bd2 / max(0.06 * br * br, 0.5))) * b_ndl * P.bake_lights[bli].col_int.w;\n"
"            if (bt == 1) {\n"
"              float bsc = -dot(b_dir, safe_norm_fb(P.bake_lights[bli].dir_cone.xyz, vec3(0.0, 0.0, -1.0)));\n"
"              float bc0 = clamp(P.bake_lights[bli].dir_cone.w, 0.05, 0.985);\n"
"              if (bsc <= bc0) continue;\n"
"              ba *= smoothstep(bc0, clamp(max(P.bake_lights[bli].meta.z, bc0 + 0.015), bc0 + 0.015, 0.999), bsc);\n"
"            }\n"
"            h_irr += P.bake_lights[bli].col_int.rgb * ba;\n"
"          }\n"
"          gi_bounce += h_irr * albedo;\n"
"        }\n"
"      }\n"
"    }\n"
"    sky_vis = float(open_cnt) / float(n_ao);\n"
"    gi_bounce /= float(n_ao);\n"
"    gi_emissive /= float(n_ao);\n"
"  }\n"

"  vec3 rad = vec3(0.0);\n"
"  if (use_sky_rad) {\n"
"    if (is_indoor) {\n"
"      rad = P.indoor_ambient.rgb * P.indoor_ambient.w * (0.55 + 0.45 * sky_vis);\n"
"      if (keep_lamps > 0.01) rad += orig * keep_lamps * (0.45 + 0.55 * (1.0 - sky_vis));\n"
"    } else {\n"
"      float ao_fac = 1.0 - sky_ao_str * (1.0 - sky_vis);\n"
"      float hemi = mix(0.62, 1.0, 0.5 + 0.5 * clamp(N.z, -1.0, 1.0));\n"
"      rad = P.outdoor_ambient.rgb * P.outdoor_ambient.w * hemi * ao_fac;\n"
"    }\n"
"  } else {\n"
"    float hemi = 0.5 + 0.5 * clamp(N.z, -1.0, 1.0);\n"
"    float ao_fac = 1.0 - sky_ao_str * (1.0 - sky_vis);\n"
"    rad = mix(P.sky_ground.rgb, P.sky_top.rgb, hemi) * ao_fac;\n"
"    if (is_indoor && keep_lamps > 0.01) rad += orig * (0.45 + 0.55 * (1.0 - sky_vis)) * keep_lamps;\n"
"  }\n"
"  rad += gi_bounce * (bounce_str * 0.85) + gi_emissive * 0.65;\n",

"  if (use_sky_rad) {\n"
"    int sl_cnt = clamp(int(P.counts0.z + 0.5), 0, 8);\n"
"    int n_pcf = (q == 2) ? 9 : ((q == 1) ? 5 : 3);\n"
"    for (int si = 0; si < sl_cnt; si++) {\n"
"      int flags = int(P.sky_lights[si].flags_dist.x + 0.5);\n"
"      float pwr = P.sky_lights[si].col_pow.w;\n"
"      if (pwr <= 0.0005) continue;\n"
"      if (is_indoor && (flags & 2) == 0) continue;\n"
"      if (!is_indoor && (flags & 1) == 0) continue;\n"
"      vec3 ldir = safe_norm(P.sky_lights[si].dir_ang.xyz);\n"
"      float ndotl = dot(N, ldir);\n"
"      if (ndotl <= 0.0) {\n"
"        if (!is_indoor) rad += P.sky_lights[si].col_pow.rgb * (pwr * bounce_str * 0.06 * sky_vis);\n"
"        continue;\n"
"      }\n"
"      float vis = 1.0;\n"
"      if (use_rays) {\n"
"        vec3 ro_sl = pos + N * (0.03 + 0.04 * (1.0 - clamp(ndotl, 0.0, 1.0)));\n"
"        vec3 lu, lv; ortho_basis(ldir, lu, lv);\n"
"        float spread = clamp(P.sky_lights[si].dir_ang.w, 0.020, 0.45);\n"
"        float reach = max(P.sky_lights[si].flags_dist.y, 250.0);\n"
"        int unocc = 0;\n"
"        for (int ri = 0; ri < n_pcf; ri++) {\n"
"          float rr = sqrt((float(ri) + 0.5) / float(n_pcf)) * spread;\n"
"          float ra = float(ri) * 2.39996323 + rot;\n"
"          vec3 rd = normalize(ldir + lu * (cos(ra) * rr) + lv * (sin(ra) * rr));\n"
"          if (!bvh_occluded(ro_sl, rd, 0.02, reach)) unocc++;\n"
"        }\n"
"        vis = float(unocc) / float(n_pcf);\n"
"      }\n"
"      float bterm = bounce_str * 0.25 * (1.0 - vis) * (0.35 + 0.65 * sky_vis);\n"
"      rad += P.sky_lights[si].col_pow.rgb * (ndotl * pwr * (vis + bterm));\n"
"    }\n"
"  } else if (sun_ndotl > 0.0 && P.sun_dir_int.w > 0.001) {\n"
"    float vis = 1.0;\n"
"    if (use_rays) {\n"
"      vec3 su, sv; ortho_basis(sdir, su, sv);\n"
"      int n_sun = (q == 2) ? 9 : ((q == 1) ? 5 : 3);\n"
"      int unocc = 0;\n"
"      for (int ri = 0; ri < n_sun; ri++) {\n"
"        float rr = sqrt((float(ri) + 0.5) / float(n_sun)) * 0.035;\n"
"        float ra = float(ri) * 2.39996323 + rot;\n"
"        vec3 rd = normalize(sdir + su * (cos(ra) * rr) + sv * (sin(ra) * rr));\n"
"        if (!bvh_occluded(ro_sun, rd, 0.02, 400.0)) unocc++;\n"
"      }\n"
"      vis = float(unocc) / float(n_sun);\n"
"    }\n"
"    rad += P.sun_color_blend.rgb * (sun_ndotl * P.sun_dir_int.w * (vis + bounce_str * 0.25 * (1.0 - vis)));\n"
"  }\n",

"  for (int li = 0; li < bl_cnt; li++) {\n"
"    if (P.bake_lights[li].col_int.w <= 0.001) continue;\n"
"    int ltype = int(P.bake_lights[li].meta.x + 0.5);\n"
"    float srad = max(P.bake_lights[li].meta.w, 0.0);\n"
"    if (ltype == 2) {\n"
"      vec3 dd = safe_norm_fb(-P.bake_lights[li].dir_cone.xyz, vec3(0.0, 0.0, 1.0));\n"
"      float ndl = max(0.0, dot(N, dd));\n"
"      if (ndl <= 0.0) continue;\n"
"      float vis = 1.0;\n"
"      if (use_rays && P.bake_lights[li].meta.y > 0.5) {\n"
"        vec3 ro_d = pos + N * (0.03 + 0.04 * (1.0 - clamp(ndl, 0.0, 1.0)));\n"
"        int n_d = (q == 2) ? 9 : ((q == 1) ? 5 : 1);\n"
"        float spread = clamp(srad * 0.08, 0.015, 0.25);\n"
"        vec3 du, dv; ortho_basis(dd, du, dv);\n"
"        int unocc = 0;\n"
"        for (int ri = 0; ri < n_d; ri++) {\n"
"          float rr = (n_d > 1) ? (sqrt((float(ri) + 0.5) / float(n_d)) * spread) : 0.0;\n"
"          float ra = float(ri) * 2.39996323 + rot;\n"
"          vec3 rd = (n_d > 1) ? normalize(dd + du * (cos(ra) * rr) + dv * (sin(ra) * rr)) : dd;\n"
"          if (!bvh_occluded(ro_d, rd, 0.02, 400.0)) unocc++;\n"
"        }\n"
"        vis = float(unocc) / float(n_d);\n"
"      }\n"
"      rad += P.bake_lights[li].col_int.rgb * (P.bake_lights[li].col_int.w * ndl * (vis + bounce_str * 0.25 * (1.0 - vis)));\n"
"      continue;\n"
"    }\n"
"    vec3 to_l = P.bake_lights[li].pos_rad.xyz - pos;\n"
"    float lrad = P.bake_lights[li].pos_rad.w;\n"
"    float d2 = dot(to_l, to_l);\n"
"    if (lrad <= 0.05 || d2 >= lrad * lrad) continue;\n"
"    float dist = sqrt(d2);\n"
"    vec3 ldir = to_l / max(dist, 0.0001);\n"
"    float ndl = dot(N, ldir);\n"
"    if (ndl <= 0.0) continue;\n"
"    float qf = 1.0 - (d2 / (lrad * lrad));\n"
"    float inv_sq = 1.0 / (1.0 + d2 / max(0.06 * lrad * lrad, 0.5));\n"
"    float atten = qf * qf * inv_sq * ndl * P.bake_lights[li].col_int.w;\n"
"    if (ltype == 1) {\n"
"      float scos = -dot(ldir, safe_norm_fb(P.bake_lights[li].dir_cone.xyz, vec3(0.0, 0.0, -1.0)));\n"
"      float cmin = clamp(P.bake_lights[li].dir_cone.w, 0.05, 0.985);\n"
"      float cmax = clamp(max(P.bake_lights[li].meta.z, cmin + 0.015), cmin + 0.015, 0.999);\n"
"      if (scos <= cmin) continue;\n"
"      atten *= smoothstep(cmin, cmax, scos);\n"
"    }\n"
"    float vis = 1.0;\n"
"    if (use_rays && P.bake_lights[li].meta.y > 0.5 && dist > 0.12) {\n"
"      vec3 ro_l = pos + N * (0.025 + 0.035 * (1.0 - clamp(ndl, 0.0, 1.0)));\n"
"      int n_lp = (q > 0 && srad > 0.01) ? ((q == 2) ? 8 : 4) : 1;\n"
"      if (n_lp == 1) {\n"
"        if (bvh_occluded(ro_l, ldir, 0.02, dist * 0.98)) vis = 0.0;\n"
"      } else {\n"
"        float sr = min(srad, dist * 0.25);\n"
"        vec3 lu, lv; ortho_basis(ldir, lu, lv);\n"
"        int unocc = 0;\n"
"        for (int ri = 0; ri < n_lp; ri++) {\n"
"          float rr = sqrt((float(ri) + 0.5) / float(n_lp)) * sr;\n"
"          float ra = float(ri) * 2.39996323 + rot;\n"
"          vec3 lp_off = P.bake_lights[li].pos_rad.xyz + lu * (cos(ra) * rr) + lv * (sin(ra) * rr) - ro_l;\n"
"          float rd_l = length(lp_off);\n"
"          if (rd_l > 0.05 && !bvh_occluded(ro_l, lp_off / rd_l, 0.02, rd_l * 0.98)) unocc++;\n"
"        }\n"
"        vis = float(unocc) / float(n_lp);\n"
"      }\n"
"    }\n"
"    rad += P.bake_lights[li].col_int.rgb * (atten * (vis + bounce_str * 0.25 * (1.0 - vis)));\n"
"  }\n"
"  b_out[idx] = vec4(soft_knee(max(rad, vec3(0.0))), 1.0);\n"
"}\n"
};

static char const *const s_cs_denoise_src[] = {
"#version 430 core\n"
"layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;\n"
"layout(std430, binding = 0) readonly buffer InBuf { vec4 b_in[]; };\n"
"layout(std430, binding = 1) readonly buffer NrmBuf { vec4 b_nrm[]; };\n"
"layout(std430, binding = 2) writeonly buffer OutBuf { vec4 b_out[]; };\n"
"layout(std430, binding = 3) readonly buffer PosBuf { vec4 b_pos[]; };\n"
"uniform int u_w;\n"
"uniform int u_h;\n"
"uniform int u_step;\n"
"vec3 safe_norm(vec3 v) {\n"
"  float l = length(v);\n"
"  return (l > 1.0e-5) ? (v / l) : vec3(0.0, 0.0, 1.0);\n"
"}\n"
"void main() {\n"
"  int px = int(gl_GlobalInvocationID.x); int py = int(gl_GlobalInvocationID.y);\n"
"  if (px >= u_w || py >= u_h) return;\n"
"  int ci = py * u_w + px;\n"
"  vec4 c = b_in[ci];\n"
"  if (c.a < 0.5) { b_out[ci] = c; return; }\n"
"  vec3 nc = safe_norm(b_nrm[ci].xyz);\n"
"  vec3 pc = b_pos[ci].xyz;\n"
"  int st = max(u_step, 1);\n"
"  float k_pos = 1.0 / max(0.25 * float(st * st), 0.25);\n"
"  vec3 sum = vec3(0.0); float wsum = 0.0;\n"
"  for (int dy = -1; dy <= 1; dy++) {\n"
"    int ny = py + dy * st; if (ny < 0 || ny >= u_h) continue;\n"
"    float ky = (dy == 0) ? 1.0 : 0.5;\n"
"    for (int dx = -1; dx <= 1; dx++) {\n"
"      int nx = px + dx * st; if (nx < 0 || nx >= u_w) continue;\n"
"      int ni = ny * u_w + nx;\n"
"      vec4 nval = b_in[ni]; if (nval.a < 0.5) continue;\n"
"      vec3 d = nval.rgb - c.rgb;\n"
"      float diff2 = dot(d, d);\n"
"      vec3 nn = safe_norm(b_nrm[ni].xyz);\n"
"      float nwt = pow(max(0.0, dot(nc, nn)), 8.0);\n"
"      float plane_d = dot(b_pos[ni].xyz - pc, nc);\n"
"      float pwt = exp(-plane_d * plane_d * k_pos);\n"
"      float kx = (dx == 0) ? 1.0 : 0.5;\n"
"      float wt = kx * ky * exp(-diff2 * 18.0) * max(0.02, nwt) * pwt;\n"
"      sum += nval.rgb * wt; wsum += wt;\n"
"    }\n"
"  }\n"
"  b_out[ci] = vec4((wsum > 0.0001) ? (sum / wsum) : c.rgb, 1.0);\n"
"}\n"
};

static char const *const s_cs_dilate_src[] = {
"#version 430 core\n"
"layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;\n"
"layout(std430, binding = 0) readonly buffer InBuf { vec4 b_in[]; };\n"
"layout(std430, binding = 1) writeonly buffer OutBuf { vec4 b_out[]; };\n"
"uniform int u_w;\n"
"uniform int u_h;\n"
"void main() {\n"
"  int px = int(gl_GlobalInvocationID.x); int py = int(gl_GlobalInvocationID.y);\n"
"  if (px >= u_w || py >= u_h) return;\n"
"  int ci = py * u_w + px;\n"
"  vec4 c = b_in[ci];\n"
"  if (c.a > 0.5) { b_out[ci] = c; return; }\n"
"  vec3 sum = vec3(0.0); int cnt = 0;\n"
"  for (int dy = -1; dy <= 1; dy++) {\n"
"    int ny = py + dy; if (ny < 0 || ny >= u_h) continue;\n"
"    for (int dx = -1; dx <= 1; dx++) {\n"
"      int nx = px + dx; if (nx < 0 || nx >= u_w || (dx == 0 && dy == 0)) continue;\n"
"      vec4 nv = b_in[ny * u_w + nx];\n"
"      if (nv.a > 0.5) { sum += nv.rgb; cnt++; }\n"
"    }\n"
"  }\n"
"  b_out[ci] = (cnt > 0) ? vec4(sum / float(cnt), 1.0) : vec4(0.0);\n"
"}\n"
};

static char const *const s_cs_pack_src[] = {
"#version 430 core\n"
"layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;\n"
"layout(std430, binding = 0) readonly buffer InBuf { vec4 b_in[]; };\n"
"layout(std430, binding = 1) readonly buffer OrigBuf { vec4 b_orig[]; };\n"
"layout(std430, binding = 2) writeonly buffer OutU32 { uint b_u32[]; };\n"
"uniform int u_w;\n"
"uniform int u_h;\n"
"uniform float u_blend;\n"
"uniform vec3 u_fallback_rgb;\n"
"uniform float u_use_fallback;\n"
"void main() {\n"
"  int px = int(gl_GlobalInvocationID.x); int py = int(gl_GlobalInvocationID.y);\n"
"  if (px >= u_w || py >= u_h) return;\n"
"  int ci = py * u_w + px;\n"
"  vec4 rad = b_in[ci];\n"
"  vec3 orig = b_orig[ci].rgb;\n"
"  vec3 col = (rad.a > 0.5) ? mix(orig, rad.rgb, clamp(u_blend, 0.0, 1.0)) : ((u_use_fallback > 0.5) ? u_fallback_rgb : orig);\n"
"  uint r = uint(clamp(col.r, 0.0, 1.0) * 255.0 + 0.5);\n"
"  uint g = uint(clamp(col.g, 0.0, 1.0) * 255.0 + 0.5);\n"
"  uint b = uint(clamp(col.b, 0.0, 1.0) * 255.0 + 0.5);\n"
"  b_u32[ci] = r | (g << 8) | (b << 16) | (255u << 24);\n"
"}\n"
};

static GLuint lm_gpu_compile_compute(char const *const *chunks, int nchunks, char const *name)
{
	GLuint sh, prog;
	GLint ok = 0;
	sh = glCreateShader(GL_COMPUTE_SHADER);
	if (!sh)
		return 0;
	glShaderSource(sh, nchunks, chunks, NULL);
	glCompileShader(sh);
	glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
	if (!ok)
	{
		char logbuf[1024];
		glGetShaderInfoLog(sh, sizeof(logbuf), NULL, logbuf);
		fprintf(stderr, "openforge_lightmap_gpu: %s compile failed: %s\n", name, logbuf);
		glDeleteShader(sh);
		return 0;
	}
	prog = glCreateProgram();
	if (!prog)
	{
		glDeleteShader(sh);
		return 0;
	}
	glAttachShader(prog, sh);
	glLinkProgram(prog);
	glDeleteShader(sh);
	glGetProgramiv(prog, GL_LINK_STATUS, &ok);
	if (!ok)
	{
		char logbuf[1024];
		glGetProgramInfoLog(prog, sizeof(logbuf), NULL, logbuf);
		fprintf(stderr, "openforge_lightmap_gpu: %s link failed: %s\n", name, logbuf);
		glDeleteProgram(prog);
		return 0;
	}
	return prog;
}

static void lm_gpu_restore_d3d_state(void)
{
	glUseProgram(0);
	glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
	xgpu_gl_end_external_pass();
	xgpu_gl_state_invalidate();
}

static int lm_gpu_ensure_init(void)
{
	if (s_gpu_ready)
		return 1;
	if (s_gpu_failed || !xgpu_gl_ready())
		return 0;
	if (!s_procs_checked)
	{
		s_procs_checked = 1;
		s_glDispatchCompute = (of_pfn_glDispatchCompute)SDL_GL_GetProcAddress("glDispatchCompute");
		s_glGetBufferSubData = (of_pfn_glGetBufferSubData)SDL_GL_GetProcAddress("glGetBufferSubData");
		s_glUniform3f = (of_pfn_glUniform3f)SDL_GL_GetProcAddress("glUniform3f");
	}
	if (!s_glDispatchCompute || !s_glGetBufferSubData || !s_glUniform3f)
	{
		s_gpu_failed = 1;
		return 0;
	}
	if (s_gpu_init_tried)
		return 0;
	s_gpu_init_tried = 1;

	s_prog_rad = lm_gpu_compile_compute(
		s_cs_radiosity_src, (int)(sizeof(s_cs_radiosity_src) / sizeof(s_cs_radiosity_src[0])), "radiosity");
	s_prog_denoise = lm_gpu_compile_compute(
		s_cs_denoise_src, (int)(sizeof(s_cs_denoise_src) / sizeof(s_cs_denoise_src[0])), "denoise");
	s_prog_dilate = lm_gpu_compile_compute(
		s_cs_dilate_src, (int)(sizeof(s_cs_dilate_src) / sizeof(s_cs_dilate_src[0])), "dilate");
	s_prog_pack = lm_gpu_compile_compute(
		s_cs_pack_src, (int)(sizeof(s_cs_pack_src) / sizeof(s_cs_pack_src[0])), "pack");

	if (!s_prog_rad || !s_prog_denoise || !s_prog_dilate || !s_prog_pack)
	{
		if (s_prog_rad) { glDeleteProgram(s_prog_rad); s_prog_rad = 0; }
		if (s_prog_denoise) { glDeleteProgram(s_prog_denoise); s_prog_denoise = 0; }
		if (s_prog_dilate) { glDeleteProgram(s_prog_dilate); s_prog_dilate = 0; }
		if (s_prog_pack) { glDeleteProgram(s_prog_pack); s_prog_pack = 0; }
		s_gpu_failed = 1;
		lm_gpu_restore_d3d_state();
		return 0;
	}

	glGenBuffers(1, &s_params_ssbo);
	glBindBuffer(GL_SHADER_STORAGE_BUFFER, s_params_ssbo);
	glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)sizeof(struct of_gpu_bake_params), NULL, GL_DYNAMIC_DRAW);
	lm_gpu_restore_d3d_state();

	s_gpu_ready = 1;
	return 1;
}

int openforge_lightmap_gpu_available(void)
{
	return lm_gpu_ensure_init();
}

int openforge_lightmap_gpu_has_scene(uint64_t geom_hash)
{
	return (s_gpu_ready && s_scene_valid && s_scene_hash == geom_hash && s_scene_tri_ssbo && s_scene_bvh_ssbo) ? 1 : 0;
}

int openforge_lightmap_gpu_upload_scene(
	uint64_t geom_hash,
	struct of_bvh_tri const *tris,
	int tri_count,
	struct of_bvh_node const *nodes,
	int node_count)
{
	if (!lm_gpu_ensure_init() || !tris || tri_count <= 0 || !nodes || node_count <= 0)
		return 0;
	if (!s_scene_tri_ssbo) glGenBuffers(1, &s_scene_tri_ssbo);
	if (!s_scene_bvh_ssbo) glGenBuffers(1, &s_scene_bvh_ssbo);

	glBindBuffer(GL_SHADER_STORAGE_BUFFER, s_scene_tri_ssbo);
	glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)tri_count * (GLsizeiptr)sizeof(*tris), tris, GL_STATIC_DRAW);

	glBindBuffer(GL_SHADER_STORAGE_BUFFER, s_scene_bvh_ssbo);
	glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)node_count * (GLsizeiptr)sizeof(*nodes), nodes, GL_STATIC_DRAW);

	s_scene_hash = geom_hash;
	s_scene_valid = 1;
	lm_gpu_restore_d3d_state();
	return 1;
}

int openforge_lightmap_gpu_has_page_gbuffer(long bsp_tag_index, int page_idx, int w, int h)
{
	if (!s_gpu_ready || page_idx < 0 || page_idx >= OF_GPU_LM_MAX_PAGES)
		return 0;
	return (s_pages[page_idx].valid &&
		s_pages[page_idx].bsp_idx == bsp_tag_index &&
		s_pages[page_idx].w == w &&
		s_pages[page_idx].h == h &&
		s_pages[page_idx].pos_ssbo &&
		s_pages[page_idx].nrm_ssbo &&
		s_pages[page_idx].orig_ssbo) ? 1 : 0;
}

int openforge_lightmap_gpu_upload_page_gbuffer(
	long bsp_tag_index,
	int page_idx,
	int w,
	int h,
	float const *pos_cov,
	float const *nrm_pad,
	float const *orig_rgb)
{
	size_t n_pix;
	GLsizeiptr bytes;
	if (!lm_gpu_ensure_init() || page_idx < 0 || page_idx >= OF_GPU_LM_MAX_PAGES ||
		w <= 0 || h <= 0 || !pos_cov || !nrm_pad || !orig_rgb)
		return 0;

	n_pix = (size_t)w * (size_t)h;
	bytes = (GLsizeiptr)(n_pix * 4u * sizeof(float));

	if (!s_pages[page_idx].pos_ssbo) glGenBuffers(1, &s_pages[page_idx].pos_ssbo);
	if (!s_pages[page_idx].nrm_ssbo) glGenBuffers(1, &s_pages[page_idx].nrm_ssbo);
	if (!s_pages[page_idx].orig_ssbo) glGenBuffers(1, &s_pages[page_idx].orig_ssbo);

	glBindBuffer(GL_SHADER_STORAGE_BUFFER, s_pages[page_idx].pos_ssbo);
	glBufferData(GL_SHADER_STORAGE_BUFFER, bytes, pos_cov, GL_STATIC_DRAW);

	glBindBuffer(GL_SHADER_STORAGE_BUFFER, s_pages[page_idx].nrm_ssbo);
	glBufferData(GL_SHADER_STORAGE_BUFFER, bytes, nrm_pad, GL_STATIC_DRAW);

	glBindBuffer(GL_SHADER_STORAGE_BUFFER, s_pages[page_idx].orig_ssbo);
	glBufferData(GL_SHADER_STORAGE_BUFFER, bytes, orig_rgb, GL_STATIC_DRAW);

	s_pages[page_idx].valid = 1;
	s_pages[page_idx].bsp_idx = bsp_tag_index;
	s_pages[page_idx].w = w;
	s_pages[page_idx].h = h;
	lm_gpu_restore_d3d_state();
	return 1;
}

static void lm_gpu_ensure_scratch(size_t n_pix)
{
	GLsizeiptr vec4_bytes = (GLsizeiptr)(n_pix * 4u * sizeof(float));
	GLsizeiptr u32_bytes = (GLsizeiptr)(n_pix * sizeof(uint32_t));
	if (s_scratch_pixels >= n_pix && s_ping_ssbo && s_pong_ssbo && s_out_u32_ssbo)
		return;
	if (!s_ping_ssbo) glGenBuffers(1, &s_ping_ssbo);
	if (!s_pong_ssbo) glGenBuffers(1, &s_pong_ssbo);
	if (!s_out_u32_ssbo) glGenBuffers(1, &s_out_u32_ssbo);

	glBindBuffer(GL_SHADER_STORAGE_BUFFER, s_ping_ssbo);
	glBufferData(GL_SHADER_STORAGE_BUFFER, vec4_bytes, NULL, GL_DYNAMIC_COPY);
	glBindBuffer(GL_SHADER_STORAGE_BUFFER, s_pong_ssbo);
	glBufferData(GL_SHADER_STORAGE_BUFFER, vec4_bytes, NULL, GL_DYNAMIC_COPY);
	glBindBuffer(GL_SHADER_STORAGE_BUFFER, s_out_u32_ssbo);
	glBufferData(GL_SHADER_STORAGE_BUFFER, u32_bytes, NULL, GL_DYNAMIC_READ);
	s_scratch_pixels = n_pix;
}

int openforge_lightmap_gpu_rebake_page(
	int page_idx,
	struct of_gpu_bake_params const *params,
	uint8_t *out_rgba)
{
	int w, h, gx, gy, dn_passes, dil_px, i;
	size_t n_pix;
	GLuint cur_in, cur_out;

	if (!lm_gpu_ensure_init() || !s_scene_valid || !params || !out_rgba ||
		page_idx < 0 || page_idx >= OF_GPU_LM_MAX_PAGES || !s_pages[page_idx].valid)
		return 0;

	w = s_pages[page_idx].w;
	h = s_pages[page_idx].h;
	n_pix = (size_t)w * (size_t)h;
	gx = (w + 7) / 8;
	gy = (h + 7) / 8;

	lm_gpu_ensure_scratch(n_pix);

	glBindBuffer(GL_SHADER_STORAGE_BUFFER, s_params_ssbo);
	glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, (GLsizeiptr)sizeof(*params), params);

	/* Pass 1: Direct Sky Radiosity + AO + BVH Soft Shadows + Bake Lights */
	glUseProgram(s_prog_rad);
	glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, s_pages[page_idx].pos_ssbo);
	glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, s_pages[page_idx].nrm_ssbo);
	glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, s_pages[page_idx].orig_ssbo);
	glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, s_scene_bvh_ssbo);
	glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, s_scene_tri_ssbo);
	glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, s_params_ssbo);
	glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, s_ping_ssbo);
	s_glDispatchCompute((GLuint)gx, (GLuint)gy, 1u);
	glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);

	cur_in = s_ping_ssbo;
	cur_out = s_pong_ssbo;

	/* Pass 2: Edge-avoiding A-Trous wavelet denoise (step = 1, 2, 4) */
	dn_passes = (int)(params->post0[0] + 0.5f);
	if (dn_passes < 0) dn_passes = 0;
	if (dn_passes > 3) dn_passes = 3;
	if (dn_passes > 0)
	{
		GLint loc_w = glGetUniformLocation(s_prog_denoise, "u_w");
		GLint loc_h = glGetUniformLocation(s_prog_denoise, "u_h");
		GLint loc_s = glGetUniformLocation(s_prog_denoise, "u_step");
		glUseProgram(s_prog_denoise);
		glUniform1i(loc_w, w);
		glUniform1i(loc_h, h);
		for (i = 0; i < dn_passes; i++)
		{
			GLuint tmp;
			int step = 1 << i;
			glUniform1i(loc_s, step);
			glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, cur_in);
			glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, s_pages[page_idx].nrm_ssbo);
			glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, cur_out);
			glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, s_pages[page_idx].pos_ssbo);
			s_glDispatchCompute((GLuint)gx, (GLuint)gy, 1u);
			glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
			tmp = cur_in; cur_in = cur_out; cur_out = tmp;
		}
	}

	/* Pass 3: UV Gutter Dilation */
	dil_px = (int)(params->post0[1] + 0.5f);
	if (dil_px < 0) dil_px = 0;
	if (dil_px > 12) dil_px = 12;
	if (dil_px > 0)
	{
		GLint loc_w = glGetUniformLocation(s_prog_dilate, "u_w");
		GLint loc_h = glGetUniformLocation(s_prog_dilate, "u_h");
		glUseProgram(s_prog_dilate);
		glUniform1i(loc_w, w);
		glUniform1i(loc_h, h);
		for (i = 0; i < dil_px; i++)
		{
			GLuint tmp;
			glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, cur_in);
			glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, cur_out);
			s_glDispatchCompute((GLuint)gx, (GLuint)gy, 1u);
			glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
			tmp = cur_in; cur_in = cur_out; cur_out = tmp;
		}
	}

	/* Pass 4: Blend & Pack RGBA8 */
	{
		GLint loc_w = glGetUniformLocation(s_prog_pack, "u_w");
		GLint loc_h = glGetUniformLocation(s_prog_pack, "u_h");
		GLint loc_b = glGetUniformLocation(s_prog_pack, "u_blend");
		GLint loc_fb = glGetUniformLocation(s_prog_pack, "u_fallback_rgb");
		GLint loc_ufb = glGetUniformLocation(s_prog_pack, "u_use_fallback");
		float use_fb = (params->sun_color_blend[3] >= 0.999f &&
			params->sun_dir_int[3] <= 0.001f &&
			params->scalars0[2] <= 0.001f &&
			params->scalars0[3] <= 0.5f) ? 1.0f : 0.0f;
		glUseProgram(s_prog_pack);
		glUniform1i(loc_w, w);
		glUniform1i(loc_h, h);
		glUniform1f(loc_b, params->sun_color_blend[3]);
		s_glUniform3f(loc_fb, params->sky_ground[0], params->sky_ground[1], params->sky_ground[2]);
		glUniform1f(loc_ufb, use_fb);
		glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, cur_in);
		glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, s_pages[page_idx].orig_ssbo);
		glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, s_out_u32_ssbo);
		s_glDispatchCompute((GLuint)gx, (GLuint)gy, 1u);
		glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT | GL_SHADER_STORAGE_BARRIER_BIT);
	}

	glBindBuffer(GL_SHADER_STORAGE_BUFFER, s_out_u32_ssbo);
	s_glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, (GLsizeiptr)(n_pix * sizeof(uint32_t)), out_rgba);

	lm_gpu_restore_d3d_state();
	return 1;
}

void openforge_lightmap_gpu_level_reset(void)
{
	int i;
	if (xgpu_gl_ready())
	{
		int any_deleted = 0;
		if (s_scene_tri_ssbo) { glDeleteBuffers(1, &s_scene_tri_ssbo); s_scene_tri_ssbo = 0; any_deleted = 1; }
		if (s_scene_bvh_ssbo) { glDeleteBuffers(1, &s_scene_bvh_ssbo); s_scene_bvh_ssbo = 0; any_deleted = 1; }
		for (i = 0; i < OF_GPU_LM_MAX_PAGES; i++)
		{
			if (s_pages[i].pos_ssbo) { glDeleteBuffers(1, &s_pages[i].pos_ssbo); any_deleted = 1; }
			if (s_pages[i].nrm_ssbo) { glDeleteBuffers(1, &s_pages[i].nrm_ssbo); any_deleted = 1; }
			if (s_pages[i].orig_ssbo) { glDeleteBuffers(1, &s_pages[i].orig_ssbo); any_deleted = 1; }
		}
		if (any_deleted)
			lm_gpu_restore_d3d_state();
	}
	s_scene_valid = 0;
	s_scene_hash = 0;
	memset(s_pages, 0, sizeof(s_pages));
}

void openforge_lightmap_gpu_shutdown(void)
{
	openforge_lightmap_gpu_level_reset();
	if (xgpu_gl_ready())
	{
		if (s_params_ssbo) { glDeleteBuffers(1, &s_params_ssbo); s_params_ssbo = 0; }
		if (s_ping_ssbo) { glDeleteBuffers(1, &s_ping_ssbo); s_ping_ssbo = 0; }
		if (s_pong_ssbo) { glDeleteBuffers(1, &s_pong_ssbo); s_pong_ssbo = 0; }
		if (s_out_u32_ssbo) { glDeleteBuffers(1, &s_out_u32_ssbo); s_out_u32_ssbo = 0; }
		if (s_prog_rad) { glDeleteProgram(s_prog_rad); s_prog_rad = 0; }
		if (s_prog_denoise) { glDeleteProgram(s_prog_denoise); s_prog_denoise = 0; }
		if (s_prog_dilate) { glDeleteProgram(s_prog_dilate); s_prog_dilate = 0; }
		if (s_prog_pack) { glDeleteProgram(s_prog_pack); s_prog_pack = 0; }
		lm_gpu_restore_d3d_state();
	}
	s_scratch_pixels = 0;
	s_gpu_ready = 0;
	s_gpu_init_tried = 0;
	s_gpu_failed = 0;
}

#endif /* HALO_GLES */
