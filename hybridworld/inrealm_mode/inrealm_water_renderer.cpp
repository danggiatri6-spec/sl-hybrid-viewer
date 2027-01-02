#include "llviewerprecompiledheaders.h"
#include "inrealm_water_renderer.h"

#include "llgl.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llenvironment.h"
#include "llvertexbuffer.h"
#include "llviewertexture.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace hybridworld::inrealm {

void setInRealmGlbWaterLevelZ(float z);
void setAutoWaterFlowmap(unsigned int tex_id);
void setCustomWaterFlowmapRgb(const std::vector<uint8_t>& rgb_bytes, int w, int h);
void clearCustomWaterFlowmap();

struct LiveOceanTuning {
    float wave_height = 0.48f;
    float wave_speed = 1.05f;
    float wave_dir_deg = 20.0f;
    float foam_scale = 1.25f;
    float shore_width = 1.0f;
    float opacity = 0.94f;
    float reflectivity = 0.92f;
    float water_hue = 0.25f;       // 0..1: Tropical Turquoise -> Cobalt Blue -> Emerald -> Violet -> Amber
    float sky_color_sync = 0.45f;  // 0..1: how strongly water color adapts to sky mood
    int water_mode = 0;            // 0=Ocean/GlassSea, 1=Lake (湖水), 2=River/Stream (溪流)
    float water_level_offset = 0.0f; // -5.0m .. +5.0m live water level adjustment for Lake/River
    float glass_sea = 0.0f;        // 0.0 = Standard Ocean, 1.0 = Tropical Glass Sea
    float seabed_enabled = 25.0f;  // Near-shore seabed fade range in meters (0..80m, 0 = off)
    float deep_rgb[3] = {0.012f, 0.102f, 0.188f};    // web3duvm #031a30
    float shallow_rgb[3] = {0.043f, 0.420f, 0.478f}; // web3duvm #0b6b7a
    float zenith_rgb[3] = {0.08f, 0.26f, 0.58f};
    float horizon_rgb[3] = {0.42f, 0.62f, 0.78f};
    float sun_rgb[3] = {1.0f, 0.95f, 0.86f};
    float sun_dir[3] = {0.45f, 0.35f, 0.82f};
    bool has_custom_env = false;
};

LiveOceanTuning& liveOceanTuning() {
    static LiveOceanTuning tuning;
    return tuning;
}

void setLiveOceanWaveHeight(float h) {
    liveOceanTuning().wave_height = std::clamp(h, 0.0f, 2.0f);
}

void setLiveOceanWaveSpeed(float s) {
    liveOceanTuning().wave_speed = std::clamp(s, 0.0f, 4.0f);
}

void setLiveOceanFoamScale(float f) {
    liveOceanTuning().foam_scale = std::clamp(f, 0.0f, 3.0f);
}

void setLiveOceanShoreWidth(float w) {
    liveOceanTuning().shore_width = std::clamp(w, 0.0f, 3.0f);
}

void setLiveOceanOpacity(float o) {
    liveOceanTuning().opacity = std::clamp(o, 0.15f, 1.0f);
}

void setLiveOceanReflectivity(float r) {
    liveOceanTuning().reflectivity = std::clamp(r, 0.0f, 1.5f);
}

void setLiveOceanWaterHue(float h) {
    liveOceanTuning().water_hue = std::clamp(h, 0.0f, 1.0f);
}

void setLiveOceanSkySync(float s) {
    liveOceanTuning().sky_color_sync = std::clamp(s, 0.0f, 1.0f);
}

void setLiveOceanGlassSea(float g) {
    liveOceanTuning().glass_sea = std::clamp(g, 0.0f, 1.0f);
}

float getLiveOceanGlassSea() {
    return liveOceanTuning().glass_sea;
}

void setLiveOceanSeabedEnabled(float e) {
    // Backward-compatible: legacy 0/1 maps to 0m / 25m; values > 1 are meters (0..80m)
    if (e <= 0.01f) {
        liveOceanTuning().seabed_enabled = 0.0f;
    } else if (e <= 1.01f) {
        liveOceanTuning().seabed_enabled = 25.0f;
    } else {
        liveOceanTuning().seabed_enabled = std::clamp(e, 0.0f, 80.0f);
    }
}

float getLiveOceanSeabedEnabled() {
    return liveOceanTuning().seabed_enabled;
}

void setLiveOceanWaveDirection(float deg) {
    float d = std::fmod(deg, 360.0f);
    if (d < 0.0f) d += 360.0f;
    liveOceanTuning().wave_dir_deg = d;
}

float getLiveOceanWaveDirection() {
    return liveOceanTuning().wave_dir_deg;
}

void setLiveWaterMode(int mode) {
    liveOceanTuning().water_mode = std::clamp(mode, 0, 2);
}

int getLiveWaterMode() {
    return liveOceanTuning().water_mode;
}

void setLiveWaterLevelOffset(float offset_m) {
    liveOceanTuning().water_level_offset = std::clamp(offset_m, -5.0f, 5.0f);
}

float getLiveWaterLevelOffset() {
    return liveOceanTuning().water_level_offset;
}

void getLiveOceanColorTuning(float& out_hue, float& out_sky_sync) {
    const auto& t = liveOceanTuning();
    out_hue = t.water_hue;
    out_sky_sync = t.sky_color_sync;
}

void getLiveOceanTuningSnapshot(
    float& out_wave_h,
    float& out_wave_s,
    float& out_foam,
    float& out_shore,
    float& out_opacity,
    float& out_reflect)
{
    const auto& t = liveOceanTuning();
    out_wave_h = t.wave_height;
    out_wave_s = t.wave_speed;
    out_foam = t.foam_scale;
    out_shore = t.shore_width;
    out_opacity = t.opacity;
    out_reflect = t.reflectivity;
}

void setLiveOceanEnvironment(
    const float zenith[3],
    const float horizon[3],
    const float sun_col[3],
    const float sun_dir[3])
{
    auto& t = liveOceanTuning();
    for (int i = 0; i < 3; ++i) {
        t.zenith_rgb[i] = zenith[i];
        t.horizon_rgb[i] = horizon[i];
        t.sun_rgb[i] = sun_col[i];
        t.sun_dir[i] = sun_dir[i];
    }
    t.has_custom_env = true;
}

void applyLiveOceanPreset(const std::string& preset) {
    auto& t = liveOceanTuning();
    if (preset == "lake") {
        t.water_mode = 1;
        t.wave_height = 0.12f; t.wave_speed = 0.65f; t.foam_scale = 0.25f;
        t.deep_rgb[0] = 0.020f; t.deep_rgb[1] = 0.133f; t.deep_rgb[2] = 0.173f;
        t.shallow_rgb[0] = 0.078f; t.shallow_rgb[1] = 0.459f; t.shallow_rgb[2] = 0.439f;
    } else if (preset == "river" || preset == "stream") {
        t.water_mode = 2;
        t.wave_height = 0.22f; t.wave_speed = 1.45f; t.foam_scale = 0.90f;
        t.deep_rgb[0] = 0.027f; t.deep_rgb[1] = 0.157f; t.deep_rgb[2] = 0.200f;
        t.shallow_rgb[0] = 0.102f; t.shallow_rgb[1] = 0.522f; t.shallow_rgb[2] = 0.486f;
    } else if (preset == "storm") {
        t.water_mode = 0;
        t.wave_height = 1.25f; t.wave_speed = 1.65f; t.foam_scale = 2.20f;
        t.deep_rgb[0] = 0.010f; t.deep_rgb[1] = 0.055f; t.deep_rgb[2] = 0.105f;
        t.shallow_rgb[0] = 0.035f; t.shallow_rgb[1] = 0.210f; t.shallow_rgb[2] = 0.260f;
    } else {
        // Default: web3duvm ocean preset
        t.water_mode = 0;
        t.wave_height = 0.48f; t.wave_speed = 1.05f; t.foam_scale = 1.25f;
        t.deep_rgb[0] = 0.012f; t.deep_rgb[1] = 0.102f; t.deep_rgb[2] = 0.188f;
        t.shallow_rgb[0] = 0.043f; t.shallow_rgb[1] = 0.420f; t.shallow_rgb[2] = 0.478f;
    }
}

namespace {

// ============================================================================
// Ultra-Water 4-Cascade Stockham GPU FFT Ocean (Humpalumps/Ultra-Water, MIT)
// Adapted for SL Viewer OpenGL 3.3 Core (Z-up)
// ============================================================================
constexpr int kFftN = 256;
constexpr int kFftLogN = 8;
constexpr int kFftCascades = 4;
constexpr float kCascadeLengths[kFftCascades] = { 160.0f, 36.0f, 9.5f, 2.1f };
constexpr float kFftLoopSeconds = 300.0f;

const char* kQuadVertexShader = R"GLSL(
#version 330 core
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)GLSL";

const char* kFftInitFragShader = R"GLSL(
#version 330 core
#define N 256
#define PI 3.14159265359
#define G 9.81
#define ST 7.4e-5

uniform vec4 uSpecA[2];
uniform vec4 uSpecB[2];
uniform vec4 uLength;
uniform vec4 uCut;
uniform float uCapFade;
uniform uint uSeed;
out vec4 outColor;

uvec2 pcg2d(uvec2 v) {
    v = v * 1664525u + 1013904223u;
    v.x += v.y * 1664525u; v.y += v.x * 1664525u;
    v ^= v >> 16u;
    v.x += v.y * 1664525u; v.y += v.x * 1664525u;
    v ^= v >> 16u;
    return v;
}

vec2 gauss(ivec2 id, int c) {
    uvec2 h = pcg2d(uvec2(id) + uvec2(uint(c) * 7919u, uint(c) * 104729u) + uSeed);
    float u1 = (float(h.x) + 1.0) / 4294967296.0;
    float u2 = float(h.y) / 4294967296.0;
    float r = sqrt(-2.0 * log(u1));
    return r * vec2(cos(2.0 * PI * u2), sin(2.0 * PI * u2));
}

float omega(float k) { return sqrt(G * k + ST * k * k * k); }

float jonswap(float w, vec4 a, vec4 b) {
    float wp = b.y;
    float sigma = w <= wp ? 0.07 : 0.09;
    float r = exp(-(w - wp) * (w - wp) / (2.0 * sigma * sigma * wp * wp));
    float iw = 1.0 / w;
    float q = wp * iw;
    return a.x * b.x * G * G * iw * iw * iw * iw * iw * exp(-1.25 * q * q * q * q) * pow(b.z, r);
}

float normalisation(float s) {
    float s2 = s * s, s3 = s2 * s, s4 = s3 * s;
    if (s < 5.0) return -0.000564 * s4 + 0.00776 * s3 - 0.044 * s2 + 0.192 * s + 0.163;
    return -4.80e-08 * s4 + 1.07e-05 * s3 - 9.53e-04 * s2 + 5.90e-02 * s + 3.93e-01;
}

float directional(float theta, float w, vec4 a, vec4 b) {
    float x = w / b.y;
    float s = x > 1.0 ? 9.77 * pow(x, -2.5) : 6.97 * pow(x, 5.0);
    s += 16.0 * tanh(min(x, 20.0)) * a.w * a.w;
    float t = theta - a.y;
    float cosine2s = normalisation(s) * pow(abs(cos(0.5 * t)), 2.0 * s);
    return mix(2.0 / PI * cos(t) * cos(t), cosine2s, a.z);
}

vec2 h0(ivec2 id, int c) {
    float L = uLength[c];
    float dk = 2.0 * PI / L;
    vec2 k = vec2(id - N / 2) * dk;
    float kl = length(k);
    float lo = c == 0 ? 1e-4 : uCut[c - 1];
    float hi = c == 3 ? 1e4 : uCut[c];
    if (kl < lo || kl > hi) return vec2(0.0);
    float w = omega(kl);
    float dwdk = (G + 3.0 * ST * kl * kl) / (2.0 * w);
    float theta = atan(k.y, k.x);
    float S = 0.0;
    for (int i = 0; i < 2; i++) {
        if (uSpecA[i].x <= 0.0) continue;
        float fade = c == 3 ? uCapFade : uSpecB[i].w;
        S += jonswap(w, uSpecA[i], uSpecB[i]) * directional(theta, w, uSpecA[i], uSpecB[i])
           * exp(-fade * fade * kl * kl);
    }
    return gauss(id, c) * sqrt(2.0 * S * dwdk / kl * dk * dk);
}

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    int c = p.y / N;
    ivec2 id = ivec2(p.x, p.y - c * N);
    vec2 a = h0(id, c);
    vec2 b = h0((N - id) % N, c);
    outColor = vec4(a, b.x, -b.y);
}
)GLSL";

const char* kFftEvolveFragShader = R"GLSL(
#version 330 core
#define N 256
#define PI 3.14159265359
#define G 9.81
#define ST 7.4e-5

uniform highp sampler2D uH0;
uniform vec4 uLength;
uniform float uTime;
layout(location = 0) out vec4 out0;
layout(location = 1) out vec4 out1;

vec2 cmul(vec2 a, vec2 b) { return vec2(a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x); }
float omega(float k) { return sqrt(G * k + ST * k * k * k); }
vec2 pack2(vec2 a, vec2 b) { return vec2(a.x - b.y, a.y + b.x); }

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    int c = p.y / N;
    vec2 k = vec2(ivec2(p.x, p.y - c * N) - N / 2) * (2.0 * PI / uLength[c]);
    float kl = length(k);
    float ik = kl > 1e-6 ? 1.0 / kl : 0.0;
    const float W0 = 2.0 * PI / 300.0;
    float ph = 2.0 * PI * fract(floor(omega(kl) / W0) * (uTime / 300.0));
    vec2 e = vec2(cos(ph), sin(ph));
    vec4 h0 = texelFetch(uH0, p, 0);
    vec2 h = cmul(h0.xy, e) + cmul(h0.zw, vec2(e.x, -e.y));
    vec2 ih = vec2(-h.y, h.x);

    vec2 dx = ih * k.x * ik, dz = ih * k.y * ik;
    vec2 dxdx = -h * k.x * k.x * ik, dzdz = -h * k.y * k.y * ik, dxdz = -h * k.x * k.y * ik;
    vec2 dydx = ih * k.x, dydz = ih * k.y;

    out0 = vec4(pack2(dx, dz), pack2(h, dxdz));
    out1 = vec4(pack2(dydx, dydz), pack2(dxdx, dzdz));
}
)GLSL";

const char* kFftStageFragShader = R"GLSL(
#version 330 core
#define N 256
#define PI 3.14159265359

uniform highp sampler2D uIn0;
uniform highp sampler2D uIn1;
uniform int uSub;
uniform int uVertical;
layout(location = 0) out vec4 out0;
layout(location = 1) out vec4 out1;

vec2 cmul(vec2 a, vec2 b) { return vec2(a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x); }

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    int i = uVertical == 1 ? p.y % N : p.x;
    int hs = uSub >> 1;
    int e = (i / uSub) * hs + (i & (hs - 1));
    ivec2 pe, po;
    if (uVertical == 1) {
        int base = p.y - i;
        pe = ivec2(p.x, base + e);
        po = ivec2(p.x, base + e + N / 2);
    } else {
        pe = ivec2(e, p.y);
        po = ivec2(e + N / 2, p.y);
    }
    float a = 2.0 * PI * float(i & (uSub - 1)) / float(uSub);
    vec2 tw = vec2(cos(a), sin(a));
    vec4 e0 = texelFetch(uIn0, pe, 0), o0 = texelFetch(uIn0, po, 0);
    vec4 e1 = texelFetch(uIn1, pe, 0), o1 = texelFetch(uIn1, po, 0);
    out0 = vec4(e0.xy + cmul(tw, o0.xy), e0.zw + cmul(tw, o0.zw));
    out1 = vec4(e1.xy + cmul(tw, o1.xy), e1.zw + cmul(tw, o1.zw));
}
)GLSL";

const char* kFftAssembleFragShader = R"GLSL(
#version 330 core
#define N 256

uniform highp sampler2D uIn0;
uniform highp sampler2D uIn1;
uniform sampler2D uPrev;
uniform int uCascade;
uniform float uLambda;
uniform float uDt;
uniform float uFoamRecovery;
layout(location = 0) out vec4 outDisp;
layout(location = 1) out vec4 outSlope;

void main() {
    ivec2 id = ivec2(gl_FragCoord.xy);
    ivec2 p = id + ivec2(0, uCascade * N);
    float s = ((id.x + id.y) & 1) == 0 ? 1.0 : -1.0;
    vec4 a = texelFetch(uIn0, p, 0) * s;
    vec4 b = texelFetch(uIn1, p, 0) * s;
    float dxx = uLambda * b.z, dzz = uLambda * b.w, dxz = uLambda * a.w;
    float jac = (1.0 + dxx) * (1.0 + dzz) - dxz * dxz;
    vec2 slope = b.xy / max(vec2(1.0 + dxx, 1.0 + dzz), vec2(0.2));
    float prev = texelFetch(uPrev, id, 0).w;
    float turb = min(jac, prev + uDt * uFoamRecovery / max(jac, 0.5));
    outDisp = vec4(uLambda * a.x, a.z, uLambda * a.y, turb);
    outSlope = vec4(slope, slope * slope);
}
)GLSL";

const char* kOceanVertexShader = R"GLSL(
#version 330 core

in vec3 a_pos;

uniform mat4 u_modelview;
uniform mat4 u_projection;
uniform vec2 u_anchor_xy;
uniform float u_base_z;
uniform float u_wave_amp;
uniform float u_ocean_half;
uniform float u_wave_dir_rad;

uniform sampler2D u_disp0;
uniform sampler2D u_disp1;
uniform sampler2D u_disp2;

out vec3 v_world_pos;
out vec2 v_uv_xy;
out vec2 v_rot_uv;
out float v_amp_scale;
out float v_amp_fade;
out float v_elevation;

void main()
{
    vec2 local_xy = a_pos.xy * u_ocean_half;
    vec2 world_xy = u_anchor_xy + local_xy;
    float c = cos(u_wave_dir_rad);
    float s = sin(u_wave_dir_rad);
    vec2 r_uv = vec2(c * local_xy.x + s * local_xy.y, -s * local_xy.x + c * local_xy.y);

    float dist_norm = clamp(length(a_pos.xy), 0.0, 1.0);
    float amp_fade = 1.0 - smoothstep(0.28, 0.85, dist_norm);
    float base_scale = clamp(u_wave_amp / 0.35, 0.0, 2.0);
    float amp_y = base_scale * amp_fade;
    // Smoothly attenuate short-wavelength cascades in coarse/distant cells and cap choppiness -> zero spiky shards!
    float near_detail = 1.0 - smoothstep(0.03, 0.18, dist_norm);
    float mid_detail  = 1.0 - smoothstep(0.10, 0.42, dist_norm);
    float amp_xz = min(base_scale, 0.22) * amp_fade * near_detail;

    // Scale broad swell (d0) freely; softly cap short choppy cascades (d1, d2) so high waves stay smooth & rolling
    float d1_scale = mid_detail * min(1.0, 1.15 / max(base_scale, 0.01));
    float d2_scale = near_detail * min(1.0, 0.85 / max(base_scale, 0.01));
    vec3 d0 = textureLod(u_disp0, r_uv / 160.0, 0.8).xyz;
    vec3 d1 = textureLod(u_disp1, r_uv / 36.0,  1.2).xyz * d1_scale;
    vec3 d2 = textureLod(u_disp2, r_uv / 9.5,   1.8).xyz * d2_scale;
    vec3 d_sum = d0 + d1 + d2;
    vec2 d_rot = vec2(d_sum.x * amp_xz, d_sum.z * amp_xz);
    vec2 d_world_xy = vec2(c * d_rot.x - s * d_rot.y, s * d_rot.x + c * d_rot.y);
    float dxy_len = length(d_world_xy);
    if (dxy_len > 0.45) {
        d_world_xy *= (0.45 / dxy_len);
    }
    float d_y = clamp(d_sum.y * amp_y, -1.8, 2.2);

    // Ultra-Water disp = (Dx, Dy(up), Dz) -> SL Z-up = (world_xy.x + Dx, world_xy.y + Dz, base_z + Dy)
    vec3 p = vec3(world_xy.x + d_world_xy.x, world_xy.y + d_world_xy.y, u_base_z + d_y);
    v_world_pos = p;
    v_uv_xy = world_xy;
    v_rot_uv = r_uv;
    v_amp_scale = max(base_scale, 0.25);
    v_amp_fade = amp_fade;
    v_elevation = d_y;

    gl_Position = u_projection * u_modelview * vec4(p, 1.0);
}
)GLSL";

const char* kOceanFragmentShaderPart1 = R"GLSL(
#version 330 core

in vec3 v_world_pos;
in vec2 v_uv_xy;
in vec2 v_rot_uv;
in float v_amp_scale;
in float v_amp_fade;
in float v_elevation;

uniform float u_time;
uniform vec3 u_camera_pos;
uniform vec2 u_anchor_xy;
uniform float u_base_z;
uniform float u_ocean_half;
uniform float u_island_radius;
uniform float u_wave_dir_rad;
uniform vec3 u_sun_dir;
uniform vec3 u_sun_color;
uniform float u_foam_scale;
uniform float u_shore_width;
uniform float u_opacity;
uniform float u_reflectivity;
uniform float u_water_hue;
uniform float u_sky_sync;
uniform float u_glass_sea;
uniform float u_seabed;
uniform int u_water_mode;
uniform vec3 u_deep_color;
uniform vec3 u_shallow_color;
uniform vec3 u_zenith_color;
uniform vec3 u_horizon_color;

uniform sampler2D u_disp0;
uniform sampler2D u_disp1;
uniform sampler2D u_disp2;
uniform sampler2D u_slope0;
uniform sampler2D u_slope1;
uniform sampler2D u_slope2;
uniform sampler2D u_slope3;
uniform sampler2D u_glb_height;
uniform int u_has_glb_height;
uniform vec3 u_glb_bounds;
uniform sampler2D u_flowmap;
uniform int u_has_flowmap;
uniform sampler2D u_planar_refl;
uniform int u_has_planar_refl;
uniform vec2 u_viewport_size;

out vec4 frag_color;

float hash21(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

float valueNoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    float a = hash21(i);
    float b = hash21(i + vec2(1.0, 0.0));
    float c = hash21(i + vec2(0.0, 1.0));
    float d = hash21(i + vec2(1.0, 1.0));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

float fbm(vec2 p) {
    float v = 0.0;
    float a = 0.5;
    mat2 rot = mat2(0.8, 0.6, -0.6, 0.8);
    for (int i = 0; i < 3; ++i) {
        v += a * valueNoise(p);
        p = rot * p * 2.05 + vec2(17.1, 31.7);
        a *= 0.5;
    }
    return v;
}

float organicFoamPattern(vec2 p, float t) {
    vec2 w1 = vec2(
        fbm(p * 0.22 + vec2(t * 0.12, -t * 0.09)),
        fbm(p * 0.22 + vec2(-t * 0.10, t * 0.13) + vec2(4.7, 2.3))
    );
    vec2 wp = p + (w1 - 0.5) * 3.6;
    float frothLarge = smoothstep(0.38, 0.78, fbm(wp * 0.42 + vec2(t * 0.16, -t * 0.11)));
    float frothMid   = smoothstep(0.35, 0.76, fbm(wp * 1.15 - vec2(t * 0.22, t * 0.16)));
    float microBubbles = smoothstep(0.58, 0.88, valueNoise(wp * 3.4 + vec2(t * 0.28, -t * 0.20)));
    return clamp(frothLarge * 0.56 + frothMid * 0.44 + microBubbles * 0.22, 0.0, 1.0);
}

vec3 sampleSeabedAndCaustics(vec2 refractedUv, float t, float waterDepth, float convergence) {
    float ripple = sin(refractedUv.x * 1.65 + fbm(refractedUv * 0.42) * 3.8 + t * 0.35) * 0.5 + 0.5;
    float fine_grain = valueNoise(refractedUv * 7.5);
    vec3 sandCol = mix(
        mix(vec3(0.42, 0.36, 0.26), vec3(0.90, 0.86, 0.74), u_glass_sea),
        mix(vec3(0.56, 0.48, 0.35), vec3(0.98, 0.94, 0.84), u_glass_sea),
        ripple * 0.78 + fine_grain * 0.22
    );
    float pebbles = valueNoise(refractedUv * 2.8);
    vec3 bed = mix(sandCol, vec3(0.30, 0.27, 0.23), smoothstep(0.68, 0.88, pebbles) * mix(0.48, 0.20, u_glass_sea));

    float reef_fade = smoothstep(0.15, 0.85, u_glass_sea);
    if (reef_fade > 0.005) {
        // 1. Swaying seagrass / seaweed meadows in shallow-to-mid lagoon pockets
        vec2 grass_sway = vec2(sin(t * 1.15 + refractedUv.y * 0.55) * 0.14, cos(t * 0.95 + refractedUv.x * 0.55) * 0.10);
        float grass_patch = fbm(refractedUv * 0.14 + vec2(1.9, 5.2));
        float grass_blades = fbm((refractedUv + grass_sway) * 1.35);
        float grass_mask = smoothstep(0.48, 0.70, grass_patch * 0.70 + grass_blades * 0.30) * smoothstep(0.03, 0.22, waterDepth) * (1.0 - smoothstep(0.72, 0.95, waterDepth));
        vec3 grass_col = mix(vec3(0.05, 0.21, 0.12), vec3(0.14, 0.36, 0.17), grass_blades);
        bed = mix(bed, grass_col, grass_mask * 0.82 * reef_fade);

        // 2. Multi-toned tropical coral reef clusters (reef rock + pink/ochre/violet corals)
        float reef_patch = fbm(refractedUv * 0.17 + vec2(3.4, 7.1));
        float reef_detail = fbm(refractedUv * 0.95);
        float coral_species = valueNoise(refractedUv * 0.55 + vec2(11.3, 4.7));
        float coral_mask = smoothstep(0.50, 0.70, reef_patch * 0.68 + reef_detail * 0.32) * smoothstep(0.05, 0.25, waterDepth);
        vec3 reef_base = mix(vec3(0.24, 0.21, 0.18), vec3(0.42, 0.33, 0.24), reef_detail);
        vec3 coral_tint = coral_species < 0.35
            ? vec3(0.74, 0.32, 0.34)   // rose/pink coral
            : (coral_species < 0.70 ? vec3(0.72, 0.54, 0.22) : vec3(0.46, 0.28, 0.54)); // ochre brain & violet staghorn
        vec3 coral_col = mix(reef_base, coral_tint, smoothstep(0.46, 0.82, reef_detail) * 0.75);
        bed = mix(bed, coral_col, coral_mask * 0.90 * reef_fade);
    }

    // Rich sunlit underwater caustics + wave-slope focusing (differential area)
    float c1 = abs(sin(refractedUv.x * 1.15 + refractedUv.y * 0.82 + t * 1.35 + fbm(refractedUv * 0.52) * 3.4));
    float c2 = abs(sin(refractedUv.x * 0.82 - refractedUv.y * 1.18 - t * 1.12 + fbm(refractedUv * 0.52 + 4.1) * 3.2));
    float caustic = pow(1.0 - min(c1, c2), 3.0) * (1.0 - smoothstep(0.02, mix(0.92, 0.98, u_glass_sea), waterDepth));
    vec3 caustic_glow = vec3(0.58, 0.96, 0.94) * caustic * mix(0.95, 1.22, u_glass_sea) * convergence;
    return bed + caustic_glow;
}

vec3 threeLayerSparkle(vec2 p, float t) {
    float l1 = valueNoise(p * 1.6 + vec2(t * 0.52, t * 0.31));
    float l2 = valueNoise(p * 2.4 + vec2(-t * 0.44, t * 0.48) + vec2(7.3, 2.1));
    float l3 = valueNoise(p * 3.5 + vec2(t * 0.29, -t * 0.61) + vec2(15.7, 9.4));
    return vec3(smoothstep(0.32, 0.58, l1 * l2 * l3));
}

// Smooth vivid ocean color palette: 0.0=Turquoise, 0.25=Cobalt Blue, 0.50=Emerald Jade, 0.75=Violet Indigo, 1.0=Amber Teal
vec3 sampleOceanPalette(float hue, out vec3 shallow_out) {
    vec3 deep0 = vec3(0.015, 0.240, 0.340); vec3 shal0 = vec3(0.060, 0.720, 0.740);
    vec3 deep1 = vec3(0.018, 0.145, 0.320); vec3 shal1 = vec3(0.055, 0.460, 0.680);
    vec3 deep2 = vec3(0.015, 0.220, 0.175); vec3 shal2 = vec3(0.080, 0.620, 0.440);
    vec3 deep3 = vec3(0.110, 0.075, 0.280); vec3 shal3 = vec3(0.280, 0.220, 0.640);
    vec3 deep4 = vec3(0.180, 0.165, 0.140); vec3 shal4 = vec3(0.460, 0.480, 0.360);
    float s = clamp(hue, 0.0, 1.0) * 4.0;
    if (s < 1.0) { shallow_out = mix(shal0, shal1, s); return mix(deep0, deep1, s); }
    if (s < 2.0) { shallow_out = mix(shal1, shal2, s - 1.0); return mix(deep1, deep2, s - 1.0); }
    if (s < 3.0) { shallow_out = mix(shal2, shal3, s - 2.0); return mix(deep2, deep3, s - 2.0); }
    shallow_out = mix(shal3, shal4, s - 3.0);
    return mix(deep3, deep4, s - 3.0);
}
)GLSL";

const char* kOceanFragmentShaderPart2 = R"GLSL(
void main()
{
    // 0. GLB Top-Down Heightmap: discard water underneath GLB land/objects, auto-detect inland river/lake vs open ocean, & compute contact foam
    float glb_contact_foam = 0.0;
    float glb_shallow_factor = 0.0;
    float glb_bed_depth = 10.0;
    float glb_coast_fade = 0.0;
    bool has_glb_bed = false;
    if (u_has_glb_height > 0) {
        vec2 hm_uv = (v_world_pos.xy - u_glb_bounds.xy) / max(u_glb_bounds.z * 2.0, 1.0) + 0.5;
        if (hm_uv.x > 0.002 && hm_uv.x < 0.998 && hm_uv.y > 0.002 && hm_uv.y < 0.998) {
            float glb_z = texture(u_glb_height, hm_uv).r;
            if (glb_z > -10000.0) {
                // Leave generous 1.8m margin past the wave surface so hardware Z-buffer handles the exact seam-free shoreline!
                if (glb_z > v_world_pos.z + 1.80) {
                    discard;
                }
                has_glb_bed = true;
                float d_vert = u_base_z - glb_z;
                glb_bed_depth = max(d_vert, 0.0);
                vec2 texel = vec2(2.5 / 1024.0);
                float n_max = max(
                    max(texture(u_glb_height, hm_uv + vec2(texel.x, 0.0)).r,
                        texture(u_glb_height, hm_uv - vec2(texel.x, 0.0)).r),
                    max(texture(u_glb_height, hm_uv + vec2(0.0, texel.y)).r,
                        texture(u_glb_height, hm_uv - vec2(0.0, texel.y)).r)
                );
                float d_edge = u_base_z - max(glb_z, n_max);
                float shore_d = min(d_vert, max(d_edge, -0.25));
                glb_shallow_factor = 1.0 - smoothstep(0.0, 4.5, glb_bed_depth);
                if (u_shore_width > 0.01) {
                    float contact_span = clamp(u_shore_width * 1.25, 0.25, 4.0);
                    float contact_band = 1.0 - smoothstep(-0.18, contact_span, shore_d);
                    float wave_lap = smoothstep(0.25, 0.92,
                        sin(shore_d * 5.0 - u_time * 2.4 + fbm(v_rot_uv * 0.42) * 4.0) * 0.5 + 0.5);
                    glb_contact_foam = clamp(contact_band * (0.55 + 0.65 * wave_lap), 0.0, 1.0);
                }
            } else if (u_seabed > 0.5) {
                // Open ocean pixel: smoothly detect proximity to GLB coastline within u_seabed meters
                float range_uv = u_seabed / max(u_glb_bounds.z * 2.0, 1.0);
                float min_t = 1.2;
                for (int r_i = 1; r_i <= 4; ++r_i) {
                    float t_r = float(r_i) * 0.25;
                    float rad = range_uv * t_r;
                    float m0 = max(
                        max(texture(u_glb_height, hm_uv + vec2(rad, 0.0)).r,
                            texture(u_glb_height, hm_uv - vec2(rad, 0.0)).r),
                        max(texture(u_glb_height, hm_uv + vec2(0.0, rad)).r,
                            texture(u_glb_height, hm_uv - vec2(0.0, rad)).r)
                    );
                    float d_rad = rad * 0.7071;
                    float m1 = max(
                        max(texture(u_glb_height, hm_uv + vec2(d_rad, d_rad)).r,
                            texture(u_glb_height, hm_uv + vec2(-d_rad, d_rad)).r),
                        max(texture(u_glb_height, hm_uv + vec2(d_rad, -d_rad)).r,
                            texture(u_glb_height, hm_uv + vec2(-d_rad, -d_rad)).r)
                    );
                    if (max(m0, m1) > u_base_z - 1.5) {
                        min_t = min(min_t, t_r);
                        break;
                    }
                }
                if (min_t <= 1.0) {
                    glb_coast_fade = 1.0 - smoothstep(0.0, 1.0, min_t);
                    if (u_shore_width > 0.01 && min_t <= 0.26) {
                        float edge_f = 1.0 - smoothstep(0.0, 0.26, min_t);
                        glb_contact_foam = max(glb_contact_foam, edge_f * 0.65);
                    }
                }
            }
        }
    }

    vec2 to_anchor = v_world_pos.xy - u_anchor_xy;
    float cam_dist = length(u_camera_pos - v_world_pos);
    float detail_fade = 1.0 - smoothstep(25.0, 145.0, cam_dist);
    float dist_norm = clamp(length(to_anchor) / max(u_ocean_half, 1.0), 0.0, 1.0);
    // Push pale horizon haze further offshore so distant ocean keeps its rich deep blue!
    float horizon_fog = smoothstep(0.62, 0.96, dist_norm);

    // 1. Sample 4-cascade FFT slopes & LEAN second-moment variance
    vec4 s0 = texture(u_slope0, v_rot_uv / 160.0);
    vec4 s1 = texture(u_slope1, v_rot_uv / 36.0);
    vec4 s2 = texture(u_slope2, v_rot_uv / 9.5);
    vec4 s3 = texture(u_slope3, v_rot_uv / 2.1);

    // Wind slicks (surfactant patches break up the far field naturally)
    float slick = smoothstep(0.3, 0.7, valueNoise(v_rot_uv * 0.025 + u_time * 0.015));
    float sl2 = mix(0.75, 1.0, slick);
    float sl3 = mix(0.45, 1.0, slick);

    float scale_slope = v_amp_scale * v_amp_fade * 1.15;
    vec2 slope_rot;
    float stream_foam_streak = 0.0;
    float cw = cos(u_wave_dir_rad);
    float sw = sin(u_wave_dir_rad);
    vec2 stream_flow_dir = vec2(cw, sw);
    if (u_water_mode == 1) {
        // Dedicated Alpine Lake (湖水): mirror-calm micro-ripples with glass-smooth wind slicks
        float lake_calm = mix(0.28, 0.72, slick);
        slope_rot = (s0.xy * 0.02 + s1.xy * 0.05 + s2.xy * sl2 * 0.32 + s3.xy * sl3 * 0.52) * (scale_slope * lake_calm);
    } else if (u_water_mode == 2) {
        // Dedicated Flowing Stream / River (溪流):
        // 1) Auto-baked valley flowmap or custom water/flowmap.png + obstacle deflection
        vec2 base_flow = vec2(cw, sw);
        vec2 local_flow = base_flow;
        float impact_foam = 0.0;
        float wake_foam = 0.0;
        float rapids_boost = 0.0;
        if (u_has_glb_height > 0 && u_glb_bounds.z > 1.0) {
            vec2 g_uv = (v_world_pos.xy - u_glb_bounds.xy) / (u_glb_bounds.z * 2.0) + vec2(0.5);
            if (g_uv.x > 0.01 && g_uv.x < 0.99 && g_uv.y > 0.01 && g_uv.y < 0.99) {
                if (u_has_flowmap > 0) {
                    vec3 fm = texture(u_flowmap, g_uv).rgb;
                    vec2 map_vec = fm.rg * 2.0 - 1.0;
                    float mlen = length(map_vec);
                    if (mlen > 0.08) {
                        vec2 mdir = map_vec / mlen;
                        local_flow = normalize(mix(base_flow, mdir, clamp(mlen * 0.85, 0.0, 0.85)));
                    }
                    rapids_boost = fm.b;
                }
                float eps_uv = 1.6 / (u_glb_bounds.z * 2.0);
                float hx1 = texture(u_glb_height, g_uv + vec2(eps_uv, 0.0)).r;
                float hx0 = texture(u_glb_height, g_uv - vec2(eps_uv, 0.0)).r;
                float hy1 = texture(u_glb_height, g_uv + vec2(0.0, eps_uv)).r;
                float hy0 = texture(u_glb_height, g_uv - vec2(0.0, eps_uv)).r;
                if (hx1 > -1e4 && hx0 > -1e4 && hy1 > -1e4 && hy0 > -1e4) {
                    vec2 grad_h = vec2(hx1 - hx0, hy1 - hy0);
                    float grad_len = length(grad_h);
                    float obs_prox = (1.0 - smoothstep(0.0, 2.4, glb_bed_depth)) * smoothstep(0.04, 0.45, grad_len);
                    if (obs_prox > 0.01) {
                        vec2 g_dir = grad_h / max(grad_len, 1e-4);
                        vec2 tang = vec2(-g_dir.y, g_dir.x);
                        if (dot(tang, local_flow) < 0.0) tang = -tang;
                        local_flow = normalize(mix(local_flow, tang, obs_prox * 0.78));
                        impact_foam = max(dot(base_flow, g_dir), 0.0) * obs_prox * 0.85;
                    }
                }
                float up_step = 2.8 / (u_glb_bounds.z * 2.0);
                float h_up1 = texture(u_glb_height, g_uv - local_flow * up_step).r;
                float h_up2 = texture(u_glb_height, g_uv - local_flow * (up_step * 2.2)).r;
                float up_obs = max(smoothstep(u_base_z - 1.1, u_base_z + 0.1, h_up1),
                                   smoothstep(u_base_z - 0.8, u_base_z + 0.15, h_up2) * 0.7);
                wake_foam = up_obs * 0.65;
            }
        }
        stream_flow_dir = local_flow;
        // 2) Valve Dual-Phase Advection (two half-cycle phases cross-faded -> zero stretching/popping)
        vec2 flow_perp = vec2(-local_flow.y, local_flow.x);
        vec2 s_uv = vec2(dot(v_world_pos.xy, local_flow), dot(v_world_pos.xy, flow_perp));
        float flow_cycle = u_time * (0.42 + rapids_boost * 0.25);
        float ph0 = fract(flow_cycle);
        float ph1 = fract(flow_cycle + 0.5);
        float ph_blend = abs(2.0 * ph0 - 1.0);
        vec2 adv0 = vec2(s_uv.x * 0.36 - ph0 * 3.8, s_uv.y * 1.45);
        vec2 adv1 = vec2(s_uv.x * 0.36 - ph1 * 3.8, s_uv.y * 1.45);
        float n1 = mix(fbm(adv0), fbm(adv1), ph_blend);
        float n1x = mix(fbm(adv0 + vec2(0.10, 0.0)), fbm(adv1 + vec2(0.10, 0.0)), ph_blend) - n1;
        float n1y = mix(fbm(adv0 + vec2(0.0, 0.10)), fbm(adv1 + vec2(0.0, 0.10)), ph_blend) - n1;
        vec2 adv2_0 = vec2(s_uv.x * 0.82 - ph0 * 5.6, s_uv.y * 2.80);
        vec2 adv2_1 = vec2(s_uv.x * 0.82 - ph1 * 5.6, s_uv.y * 2.80);
        float n2 = mix(fbm(adv2_0), fbm(adv2_1), ph_blend);
        float n2x = mix(fbm(adv2_0 + vec2(0.07, 0.0)), fbm(adv2_1 + vec2(0.07, 0.0)), ph_blend) - n2;
        float n2y = mix(fbm(adv2_0 + vec2(0.0, 0.07)), fbm(adv2_1 + vec2(0.0, 0.07)), ph_blend) - n2;
        vec2 flow_slope = vec2(n1x * 1.7 + n2x * 1.2, n1y * 2.6 + n2y * 1.9) * clamp(0.45 + v_amp_scale * 0.9, 0.25, 1.85);
        slope_rot = flow_slope + s3.xy * (0.24 * scale_slope);
        // 3) Directional whitewater ribbons + upstream impact + downstream wake trails + rapids boost
        float ribbon = smoothstep(0.56, 0.85, n1 * 0.55 + n2 * 0.45);
        float streak_base = ribbon * smoothstep(0.42, 0.78, valueNoise(vec2(s_uv.x * 0.16 - ph0 * 2.4, s_uv.y * 1.7)));
        stream_foam_streak = clamp((streak_base * (0.65 + rapids_boost * 0.55) + wake_foam * ribbon * 0.95 + impact_foam) * clamp(u_foam_scale * 0.75, 0.0, 1.25), 0.0, 0.92);
    } else if (has_glb_bed) {
        // Inland river / lake over GLB bed: suppress 160m/36m ocean swells, emphasize crisp 9.5m/2.1m ripples
        float calm = mix(0.42, 0.72, clamp(glb_bed_depth / 5.0, 0.0, 1.0));
        slope_rot = (s0.xy * 0.14 + s1.xy * 0.24 + s2.xy * sl2 * 0.85 + s3.xy * sl3 * 1.15) * (scale_slope * calm);
    } else {
        slope_rot = (s0.xy + s1.xy + s2.xy * sl2 + s3.xy * sl3) * scale_slope;
    }
    vec2 slope = vec2(cw * slope_rot.x - sw * slope_rot.y, sw * slope_rot.x + cw * slope_rot.y);
    vec3 N = normalize(vec3(-slope.x, -slope.y, 1.0));

    // LEAN slope variance -> anti-aliased specular roughness in distance
    vec2 m2 = (s0.zw + s1.zw + s2.zw * (sl2 * sl2) + s3.zw * (sl3 * sl3)) * (scale_slope * scale_slope);
    vec2 var_xy = max(vec2(0.0004), m2 - slope_rot * slope_rot);
    float roughness = clamp(sqrt(var_xy.x + var_xy.y) * 0.85 + 0.016, 0.018, 0.38);
    if (u_water_mode == 1) {
        roughness = clamp(roughness * 0.45, 0.008, 0.14);
    }

    vec3 V = normalize(u_camera_pos - v_world_pos);
    vec3 L = normalize(u_sun_dir);
    vec3 H = normalize(L + V);
)GLSL";

const char* kOceanFragmentShaderPart3 = R"GLSL(
    // 2. Island coastal shallow-to-deep bathymetry
    float dist_island = length(to_anchor);
    float inner_r = u_island_radius * 0.38;
    float outer_r = u_island_radius * 1.48;
    float water_depth = clamp((dist_island - inner_r) / max(outer_r - inner_r, 1.0), 0.0, 1.0);
    if (has_glb_bed) {
        water_depth = min(water_depth, mix(0.85, 0.04, glb_shallow_factor));
    }
    float coastal_zone = 1.0 - smoothstep(0.0, 0.52, water_depth);

    // 3. Physical Fresnel (Schlick F0=0.02) + Sky Dome Reflection
    float ndotv = max(dot(N, V), 0.001);
    float fresnel = clamp(0.02 + 0.98 * pow(1.0 - ndotv, 4.4), 0.02, 0.94);

    vec3 R = reflect(-V, N);
    if (R.z < 0.02) R.z = 0.02;
    R = normalize(R);
    float sky_up = clamp(R.z, 0.0, 1.0);
    vec3 sky_refl = mix(u_horizon_color, u_zenith_color, pow(sky_up, 0.56));
    float sun_vis = smoothstep(-0.08, 0.08, L.z);
    float sun_dot = max(dot(R, L), 0.0);
    sky_refl += u_sun_color * (pow(sun_dot, 22.0) * 0.28 + pow(sun_dot, 180.0) * 0.52) * sun_vis;
    // Real planar mirror reflection of GLB mountains & trees (Lake / River / Ocean)
    float planar_hit_alpha = 0.0;
    if (u_has_planar_refl > 0 && u_viewport_size.x > 1.0 && u_viewport_size.y > 1.0) {
        vec2 screen_uv = gl_FragCoord.xy / u_viewport_size;
        float distort_amp = (u_water_mode == 1) ? 0.015 : ((u_water_mode == 2) ? 0.026 : 0.036);
        vec2 refl_uv = clamp(screen_uv + N.xy * distort_amp, vec2(0.002), vec2(0.998));
        vec4 planar = texture(u_planar_refl, refl_uv);
        planar_hit_alpha = clamp(planar.a, 0.0, 1.0);
        float planar_strength = (u_water_mode == 1) ? 0.96 : ((u_water_mode == 2) ? 0.80 : 0.74);
        sky_refl = mix(sky_refl, planar.rgb, planar_hit_alpha * planar_strength);
    } else if (u_water_mode == 1 && u_has_glb_height > 0 && u_glb_bounds.z > 1.0) {
        // Fallback silhouette reflection when planar FBO is unavailable
        vec2 r_horiz = normalize(R.xy + vec2(1e-5, 0.0));
        float mtn_hit = 0.0;
        for (int ri = 0; ri < 2; ++ri) {
            float d_m = (ri == 0) ? 22.0 : 62.0;
            vec2 sample_xy = v_world_pos.xy + r_horiz * d_m;
            vec2 r_uv = (sample_xy - u_glb_bounds.xy) / (u_glb_bounds.z * 2.0) + vec2(0.5);
            if (r_uv.x > 0.0 && r_uv.x < 1.0 && r_uv.y > 0.0 && r_uv.y < 1.0) {
                float hz = texture(u_glb_height, r_uv).r;
                if (hz > -1e4) {
                    float ray_z = v_world_pos.z + R.z * d_m;
                    mtn_hit = max(mtn_hit, smoothstep(-1.0, 8.0, hz - ray_z) * ((ri == 0) ? 0.85 : 0.65));
                }
            }
        }
        if (mtn_hit > 0.01) {
            vec3 mtn_refl = mix(vec3(0.05, 0.11, 0.09), u_horizon_color * 0.42, clamp(sky_up * 2.2, 0.0, 1.0));
            sky_refl = mix(sky_refl, mtn_refl, mtn_hit * 0.82);
        }
    }

    // 4. Custom Water Hue + Sky-Adaptive Tint + Coastal Turquoise -> Deep Beer-Lambert
    vec3 custom_shallow;
    vec3 custom_deep = sampleOceanPalette(u_water_hue, custom_shallow);
    vec3 sky_tint_deep = clamp(u_zenith_color * 0.48 + u_horizon_color * 0.30, vec3(0.01), vec3(0.42));
    vec3 sky_tint_shal = clamp(u_horizon_color * 0.68 + u_zenith_color * 0.36, vec3(0.03), vec3(0.82));
    float sync = clamp(u_sky_sync, 0.0, 1.0);
    vec3 final_deep = mix(mix(custom_deep, sky_tint_deep, sync * 0.48), vec3(0.012, 0.09, 0.26), mix(0.55, 0.78, u_glass_sea));
    vec3 final_shal = mix(mix(custom_shallow, sky_tint_shal, sync * 0.55), vec3(0.10, 0.88, 0.84), u_glass_sea * 0.82);

    vec3 coastal_aqua = mix(final_shal * 1.18, mix(vec3(0.10, 0.76, 0.78), vec3(0.16, 0.94, 0.88), u_glass_sea), 0.40 * (1.0 - sync) + u_glass_sea * 0.48);
    vec3 shallow_mix = mix(coastal_aqua, final_shal, smoothstep(0.0, mix(0.32, 0.46, u_glass_sea), water_depth));
    // Strong near-shallow -> mid-cerulean -> far-deep sapphire gradient!
    float offshore_deep = smoothstep(0.06, 0.52, dist_norm);
    float combined_depth = clamp(max(smoothstep(mix(0.16, 0.30, u_glass_sea), mix(0.84, 0.92, u_glass_sea), water_depth), offshore_deep), 0.0, 1.0);
    vec3 water_body = mix(shallow_mix, final_deep, combined_depth);
    if (u_glass_sea > 0.01) {
        // Unified spectral Beer-Lambert optical absorption blended smoothly by u_glass_sea
        vec3 sigma_rgb = vec3(2.85, 0.72, 0.44);
        vec3 transmittance = exp(-max(combined_depth, 0.0) * 2.35 * sigma_rgb);
        vec3 lagoon_deep = vec3(0.010, 0.085, 0.24);
        vec3 lagoon_shallow = vec3(0.12, 0.90, 0.84);
        vec3 beer_lambert = mix(lagoon_deep, lagoon_shallow, transmittance);
        water_body = mix(water_body, beer_lambert, u_glass_sea * 0.62);
    }

    float water_clarity = 1.0 - clamp(u_opacity, 0.15, 1.0);
    // Near-shore seabed only (smooth fade from shore to u_seabed meters offshore; never overlay grid on inland GLB river/lake beds)
    float near_shore_seabed = 0.0;
    if (u_seabed > 0.5 && !has_glb_bed) {
        if (u_has_glb_height > 0) {
            near_shore_seabed = glb_coast_fade;
        } else {
            float shore_dist_m = max(0.0, dist_island - inner_r);
            near_shore_seabed = 1.0 - smoothstep(0.0, u_seabed, shore_dist_m);
        }
    }
    if (has_glb_bed) {
        // Beer-Lambert crystal river/lake depth absorption + subtle sunlit underwater caustics
        vec3 absorb = exp(-glb_bed_depth * vec3(0.46, 0.16, 0.10));
        vec3 crystal_shallow = mix(final_shal * 1.18, vec3(0.10, 0.68, 0.64), 0.32);
        water_body = mix(final_deep * 0.92, crystal_shallow, clamp(absorb.g, 0.0, 1.0));
        float c_vis = smoothstep(0.15, 0.75, glb_bed_depth) * (1.0 - smoothstep(1.8, 4.5, glb_bed_depth));
        if (c_vis > 0.01) {
            vec2 cuv = v_uv_xy + slope * 0.35;
            if (u_water_mode == 2) {
                // Stream bed caustics advected downstream along local flow vector
                cuv -= stream_flow_dir * (u_time * 1.15);
            }
            float ca1 = abs(sin(cuv.x * 1.45 + cuv.y * 0.95 + u_time * 1.2 + fbm(cuv * 0.55) * 3.0));
            float ca2 = abs(sin(cuv.x * 0.92 - cuv.y * 1.38 - u_time * 1.05 + fbm(cuv * 0.55 + 3.7) * 3.0));
            float caust = pow(1.0 - min(ca1, ca2), 3.5) * c_vis;
            water_body += vec3(0.45, 0.88, 0.86) * caust * (u_water_mode == 2 ? 0.58 : 0.42) * sun_vis;
        }
    }
    if (near_shore_seabed > 0.005) {
        vec2 refracted_uv = v_uv_xy + slope * (0.48 + water_depth * 0.44);
        float wave_conv = clamp(1.0 / max(0.42, 1.0 + (slope.x + slope.y) * 1.35), 0.55, 2.2);
        float bed_depth_param = clamp(1.0 - near_shore_seabed, 0.0, 1.0);
        vec3 seabed_col = sampleSeabedAndCaustics(refracted_uv, u_time, bed_depth_param, wave_conv);
        float seabed_vis = near_shore_seabed * (1.0 - fresnel * mix(0.42, 0.22, u_glass_sea));
        float clarity_mix = clamp(seabed_vis * mix(0.68 + water_clarity * 0.30, 0.86 + water_clarity * 0.12, u_glass_sea), 0.0, 0.96);
        vec3 tint_mod = mix(vec3(1.0), coastal_aqua * 1.24, mix(0.28, 0.14, u_glass_sea) * (1.0 - water_clarity * 0.65));
        water_body = mix(water_body, seabed_col * tint_mod, clarity_mix);
    }

    vec3 sss_dir = normalize(L + N * 0.45);
    float sss_back = pow(clamp(dot(V, -sss_dir), 0.0, 1.0), 3.0);
    float sss_crest = smoothstep(-0.05, 0.42, v_elevation) * (1.0 - coastal_zone * 0.35);
    water_body += mix(final_shal, vec3(0.10, 0.82, 0.76), 0.35) * (sss_back * 0.75 + 0.24) * sss_crest * 0.58;

    float ndotl = max(dot(N, L), 0.0) * sun_vis;
    float sky_lum = dot(u_zenith_color, vec3(0.3, 0.59, 0.11));
    float ambient_base = mix(0.32, 0.72, clamp(sky_lum * 2.1, 0.0, 1.0));
    vec3 lit_body = water_body * (ambient_base + 0.44 * ndotl);
    float depth_refl_mod = mix(0.28, 1.0, smoothstep(0.05, 0.58, water_depth));
    float far_refl_damp = mix(1.0, 0.68, smoothstep(0.18, 0.72, dist_norm));
    float lake_refl_boost = (u_water_mode == 1) ? (planar_hit_alpha * 0.34) : (planar_hit_alpha * 0.16);
    float refl_mix = (u_water_mode == 1)
        ? clamp((fresnel * 0.85 + 0.14 + lake_refl_boost) * mix(0.55, 1.0, depth_refl_mod) * u_reflectivity, 0.0, 0.92)
        : clamp((fresnel * 0.58 + 0.05 + lake_refl_boost) * depth_refl_mod * far_refl_damp * u_reflectivity, 0.0, 0.76);
    vec3 surface_col = mix(lit_body, sky_refl, refl_mix);

    // 5. Dual-Lobe Sun Glint + LEAN Roughness + 3-Layer Sliding Diamond Sparkles
    float alpha_r = roughness * roughness;
    float ndoth = max(dot(N, H), 0.0);
    float denom = ndoth * ndoth * (alpha_r * alpha_r - 1.0) + 1.0;
    float ggx = (alpha_r * alpha_r) / max(3.14159265 * denom * denom, 0.0005);
    float sparkle_mask = threeLayerSparkle(v_uv_xy * 0.62, u_time).x * pow(max(dot(R, L), 0.0), 6.0) * detail_fade * 1.25;
    float glint_fade = 1.0 - horizon_fog * 0.55;
    vec3 sun_spec = u_sun_color * (min(ggx * fresnel * 0.32, 1.15) + pow(ndoth, 36.0) * 0.18 + sparkle_mask) * sun_vis * glint_fade * mix(0.2, 1.4, clamp(u_reflectivity / 1.5, 0.0, 1.0));

    // 6. Feathery Sea Foam (FFT Jacobian Crests + Coastal Surf Rings)
    float turb0 = texture(u_disp0, v_rot_uv / 160.0).w;
    float turb1 = texture(u_disp1, v_rot_uv / 36.0).w;
    float turb2 = texture(u_disp2, v_rot_uv / 9.5).w;
    float turb = min(turb0, min(turb1, turb2));

    float foam_noise = fbm(v_rot_uv * 0.34 + vec2(u_time * 0.16, -u_time * 0.12));
    float soft_froth = organicFoamPattern(v_rot_uv, u_time);

    float shore_span = clamp(0.16 + u_shore_width * 0.30, 0.04, 1.0);
    float warped_depth = clamp(water_depth + (foam_noise - 0.5) * 0.16, 0.0, 1.0);
    float shore_mask = (1.0 - smoothstep(0.0, shore_span, warped_depth)) * smoothstep(0.0, 0.03, water_depth);
    float wave_wash = smoothstep(0.35, 0.95, sin(warped_depth * 13.0 + u_time * 1.9 + foam_noise * 4.2) * 0.5 + 0.5);
    float shore_strength = clamp(u_shore_width, 0.0, 3.0);
    float coastal_foam = clamp(shore_mask * (soft_froth * 0.85 + wave_wash * soft_froth * 0.75) * clamp(shore_strength * 0.62, 0.0, 1.45), 0.0, 0.96);

    float jac_fold = smoothstep(0.88, 0.32, turb);
    float crest_wave = max(jac_fold, smoothstep(0.18, 0.52, v_elevation));
    float whitecap_foam = crest_wave * soft_froth * 1.15 * clamp(u_foam_scale, 0.0, 2.5);
    float web_boost = clamp((u_foam_scale - 0.7) * 0.38, 0.0, 0.80);
    float open_foam = smoothstep(0.45, 0.82, foam_noise) * soft_froth * web_boost;

    float glb_foam = glb_contact_foam * (0.45 + 0.75 * soft_froth) * clamp(u_shore_width * 0.75, 0.0, 1.85);
    float total_foam = 0.0;
    if (u_water_mode == 1) {
        // Lake: no ocean whitecaps or rolling surf rings, only delicate shoreline contact foam
        total_foam = clamp(glb_foam * 0.45 + coastal_foam * 0.12, 0.0, 0.65) * (1.0 - horizon_fog * 0.85);
    } else if (u_water_mode == 2) {
        // Stream / River: directional whitewater streaks + rock/bank contact foam (no ocean surf rings)
        total_foam = clamp(stream_foam_streak + glb_foam * 1.15, 0.0, 0.92) * (1.0 - horizon_fog * 0.85);
    } else {
        // Unified Ocean + Glass Sea shoreline: blend dynamic swash run-up/backwash lace foam smoothly
        float swash_phase = u_time * 1.55 + foam_noise * 3.0;
        float surge_front = sin(warped_depth * 17.0 - swash_phase) * 0.5 + 0.5;
        float swash_band = (1.0 - smoothstep(0.0, clamp(0.22 + u_shore_width * 0.32, 0.06, 1.0), warped_depth));
        float swash_lace = smoothstep(0.44, 0.86, surge_front * 0.62 + soft_froth * 0.54) * swash_band;
        float dynamic_shore = mix(coastal_foam, clamp(swash_lace * 0.86 + coastal_foam * 0.42, 0.0, 0.96), 0.55 * u_glass_sea + 0.25);
        total_foam = clamp(dynamic_shore + whitecap_foam + open_foam + glb_foam, 0.0, 0.96) * (1.0 - horizon_fog * 0.85);
    }
    vec3 shaded_foam = vec3(0.95, 0.98, 1.0) * (max(ambient_base, 0.62) + 0.26 * ndotl);

    // Match sky dome's horizon scattering band so ocean horizon melts seamlessly into sky!
    float h_sun_amt = max(dot(-V, L), 0.0);
    vec3 exact_horizon = u_horizon_color + u_sun_color * (0.05 + 0.16 * pow(h_sun_amt, 3.0)) * smoothstep(-0.20, 0.05, L.z);

    vec3 final_col = mix(surface_col + sun_spec, shaded_foam, total_foam);
    final_col = mix(final_col, exact_horizon, horizon_fog);
    final_col = clamp(final_col, vec3(0.0), vec3(0.92));

    float alpha = has_glb_bed
        ? (smoothstep(0.0, 0.38, glb_bed_depth) * mix(0.32, min(u_opacity, 0.86), smoothstep(0.25, 3.8, glb_bed_depth)))
        : ((near_shore_seabed > 0.005)
            ? mix(u_opacity * 0.88, 1.0, 1.0 - near_shore_seabed)
            : mix(u_opacity * 0.78, 1.0, smoothstep(0.05, 0.45, water_depth)));
    alpha = max(alpha, total_foam * 0.94);
    alpha = mix(alpha, 1.0, horizon_fog);

    // 7. Underwater View (Snell's Window + Total Internal Reflection + Beer-Lambert Water Fog)
    // Only trigger when camera is genuinely below mean sea level (u_base_z), never on tall wave crests above camera!
    if (u_camera_pos.z < u_base_z - 0.15) {
        vec3 N_down = normalize(-N);
        float cos_theta = clamp(dot(N_down, V), 0.0, 1.0);
        // Critical angle for water->air is ~48.6 deg (cos ~= 0.661)
        float snell_window = smoothstep(0.56, 0.74, cos_theta);
        vec3 refracted_sky = mix(u_horizon_color * 1.15, u_zenith_color * 1.25 + vec3(0.06, 0.14, 0.18), clamp(-V.z * 0.8 + 0.25, 0.0, 1.0));
        float sun_shaft = pow(max(dot(-V, L), 0.0), 10.0) * smoothstep(-0.1, 0.25, L.z);
        vec3 window_col = refracted_sky * (0.95 + 0.45 * sun_vis) + u_sun_color * sun_shaft * 1.15;
        vec3 tir_col = mix(vec3(0.012, 0.11, 0.20), vec3(0.04, 0.34, 0.38), clamp(u_glass_sea * 0.7 + 0.25, 0.0, 1.0));
        tir_col += vec3(0.18, 0.52, 0.54) * smoothstep(0.15, 0.55, abs(v_elevation)) * 0.35;
        vec3 uw_col = mix(tir_col, window_col, snell_window);
        // Soft sunlit silhouette of foam from below
        uw_col = mix(uw_col, vec3(0.76, 0.90, 0.92), total_foam * 0.45);
        // Underwater Beer-Lambert distance fog
        vec3 uw_fog_col = mix(vec3(0.015, 0.13, 0.24), vec3(0.04, 0.38, 0.42), u_glass_sea * 0.65);
        float uw_fog = 1.0 - exp(-cam_dist * mix(0.036, 0.022, u_glass_sea));
        uw_col = mix(uw_col, uw_fog_col, clamp(uw_fog, 0.0, 0.96));
        frag_color = vec4(clamp(uw_col, vec3(0.0), vec3(0.95)), 0.96);
        return;
    }

    frag_color = vec4(final_col, alpha);
}
)GLSL";

struct OceanGlState {
    // Ocean mesh & render program
    GLuint program = 0;
    GLuint vao = 0;
    GLuint vbo = 0;
    GLuint ebo = 0;
    GLsizei index_count = 0;
    bool attempted_init = false;

    // 4-Cascade GPU FFT simulation programs & resources
    GLuint prog_init = 0;
    GLuint prog_evolve = 0;
    GLuint prog_fft = 0;
    GLuint prog_assemble = 0;
    GLuint fbo_h0 = 0;
    GLuint fbo_fft = 0;
    GLuint fbo_out = 0;
    GLuint fft_vao = 0;
    GLuint h0_tex = 0;
    GLuint ping_tex[2] = {0, 0};
    GLuint pong_tex[2] = {0, 0};
    GLuint disp_tex[kFftCascades][2] = {};
    GLuint slope_tex[kFftCascades][2] = {};
    int parity = 0;
    bool h0_ready = false;
    double last_sim_time = -1.0;

    // Uniform locations: OceanSurface
    GLint u_modelview = -1;
    GLint u_projection = -1;
    GLint u_time = -1;
    GLint u_camera_pos = -1;
    GLint u_anchor_xy = -1;
    GLint u_base_z = -1;
    GLint u_wave_amp = -1;
    GLint u_ocean_half = -1;
    GLint u_wave_dir_rad = -1;
    GLint u_island_radius = -1;
    GLint u_sun_dir = -1;
    GLint u_sun_color = -1;
    GLint u_foam_scale = -1;
    GLint u_shore_width = -1;
    GLint u_opacity = -1;
    GLint u_reflectivity = -1;
    GLint u_water_hue = -1;
    GLint u_sky_sync = -1;
    GLint u_glass_sea = -1;
    GLint u_seabed = -1;
    GLint u_water_mode = -1;
    GLint u_deep_color = -1;
    GLint u_shallow_color = -1;
    GLint u_zenith_color = -1;
    GLint u_horizon_color = -1;
    GLint u_disp[kFftCascades] = {-1, -1, -1, -1};
    GLint u_slope[kFftCascades] = {-1, -1, -1, -1};
    GLint u_glb_height = -1;
    GLint u_has_glb_height = -1;
    GLint u_glb_bounds = -1;
    GLint u_flowmap = -1;
    GLint u_has_flowmap = -1;
    GLint u_planar_refl = -1;
    GLint u_has_planar_refl = -1;
    GLint u_viewport_size = -1;

    // Baked GLB top-down heightmap, flowmap & planar reflection info
    GLuint planar_refl_tex = 0;
    int planar_vp_w = 0;
    int planar_vp_h = 0;
    GLuint glb_height_tex = 0;
    float glb_center_x = 0.0f;
    float glb_center_y = 0.0f;
    float glb_half_extent = 1.0f;
    GLuint auto_flowmap_tex = 0;
    GLuint custom_flowmap_tex = 0;
    bool has_pending_custom_flowmap = false;
    bool clear_custom_flowmap = false;
    std::vector<uint8_t> pending_flowmap_rgb;
    int pending_flowmap_w = 0;
    int pending_flowmap_h = 0;

    // Uniform locations: FFT passes
    GLint init_uSpecA0 = -1, init_uSpecA1 = -1, init_uSpecB0 = -1, init_uSpecB1 = -1;
    GLint init_uLength = -1, init_uCut = -1, init_uCapFade = -1, init_uSeed = -1;
    GLint evo_uH0 = -1, evo_uLength = -1, evo_uTime = -1;
    GLint fft_uIn0 = -1, fft_uIn1 = -1, fft_uSub = -1, fft_uVertical = -1;
    GLint asm_uIn0 = -1, asm_uIn1 = -1, asm_uPrev = -1, asm_uCascade = -1;
    GLint asm_uLambda = -1, asm_uDt = -1, asm_uFoamRecovery = -1;
};

OceanGlState& oceanGl() {
    static OceanGlState state;
    return state;
}

GLuint compileShaderStage(GLenum type, const char* src, const char* label) {
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &src, nullptr);
    glCompileShader(shader);
    GLint ok = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024] = {};
        glGetShaderInfoLog(shader, sizeof(log) - 1, nullptr, log);
        LL_WARNS("InRealm") << "Ocean shader compile failed (" << label << "): " << log << LL_ENDL;
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

static uint64_t fnv1a64(uint64_t h, const void* data, size_t len) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint64_t>(p[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

static std::filesystem::path oceanShaderCachePath(const char* vs_src, const char* fs_src, const char* label, bool bind_pos_attrib) {
    std::filesystem::path dir;
#ifdef _WIN32
    if (const char* local = std::getenv("LOCALAPPDATA")) {
        dir = std::filesystem::path(local) / "InRealmViewer" / "shader_cache";
    }
#endif
    if (dir.empty()) {
        std::error_code ec;
        dir = std::filesystem::temp_directory_path(ec) / "InRealmViewer_shader_cache";
    }
    uint64_t h = 14695981039346656037ULL;
    if (vs_src) h = fnv1a64(h, vs_src, std::strlen(vs_src));
    if (fs_src) h = fnv1a64(h, fs_src, std::strlen(fs_src));
    const uint8_t bp = bind_pos_attrib ? 1 : 0;
    h = fnv1a64(h, &bp, 1);
    const char* vendor = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
    const char* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
    if (vendor) h = fnv1a64(h, vendor, std::strlen(vendor));
    if (renderer) h = fnv1a64(h, renderer, std::strlen(renderer));
    if (version) h = fnv1a64(h, version, std::strlen(version));
    char fname[128] = {};
    std::snprintf(fname, sizeof(fname), "ocean_%s_%016llx.bin",
                  label ? label : "prog", static_cast<unsigned long long>(h));
    return dir / fname;
}

GLuint linkProgram(const char* vs_src, const char* fs_src, const char* label, bool bind_pos_attrib = false) {
    const std::filesystem::path cache_path = oceanShaderCachePath(vs_src, fs_src, label, bind_pos_attrib);
    constexpr uint32_t kCacheMagic = 0x42535249u; // 'IRSB'

    // Fast path: load pre-compiled OpenGL program binary from disk cache (~5ms instead of ~1s/program)
    if (glProgramBinary) {
        std::ifstream in(cache_path, std::ios::binary);
        if (in.is_open()) {
            uint32_t header[3] = {};
            if (in.read(reinterpret_cast<char*>(header), sizeof(header)) &&
                header[0] == kCacheMagic && header[2] > 0 && header[2] < 32u * 1024u * 1024u) {
                std::vector<char> bin(header[2]);
                if (in.read(bin.data(), static_cast<std::streamsize>(bin.size()))) {
                    GLuint prog = glCreateProgram();
                    glProgramBinary(prog, static_cast<GLenum>(header[1]), bin.data(), static_cast<GLsizei>(bin.size()));
                    GLint linked = GL_FALSE;
                    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
                    if (linked) {
                        return prog;
                    }
                    glDeleteProgram(prog);
                }
            }
        }
    }

    GLuint vs = compileShaderStage(GL_VERTEX_SHADER, vs_src, label);
    GLuint fs = compileShaderStage(GL_FRAGMENT_SHADER, fs_src, label);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return 0;
    }
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    if (bind_pos_attrib) {
        glBindAttribLocation(prog, 0, "a_pos");
    }
    if (glProgramParameteri) {
        glProgramParameteri(prog, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
    }
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint linked = GL_FALSE;
    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[1024] = {};
        glGetProgramInfoLog(prog, sizeof(log) - 1, nullptr, log);
        LL_WARNS("InRealm") << "Ocean shader link failed (" << label << "): " << log << LL_ENDL;
        glDeleteProgram(prog);
        return 0;
    }

    // Save compiled program binary to disk cache for near-instant subsequent launches
    if (glGetProgramBinary) {
        GLint bin_len = 0;
        glGetProgramiv(prog, GL_PROGRAM_BINARY_LENGTH, &bin_len);
        if (bin_len > 0 && bin_len < 32 * 1024 * 1024) {
            std::vector<char> bin(static_cast<size_t>(bin_len));
            GLsizei out_len = 0;
            GLenum bin_fmt = 0;
            glGetProgramBinary(prog, bin_len, &out_len, &bin_fmt, bin.data());
            if (out_len > 0) {
                std::error_code ec;
                std::filesystem::create_directories(cache_path.parent_path(), ec);
                std::ofstream out(cache_path, std::ios::binary | std::ios::trunc);
                if (out.is_open()) {
                    const uint32_t header[3] = { kCacheMagic, static_cast<uint32_t>(bin_fmt), static_cast<uint32_t>(out_len) };
                    out.write(reinterpret_cast<const char*>(header), sizeof(header));
                    out.write(bin.data(), out_len);
                }
            }
        }
    }
    return prog;
}

GLuint createTexture2D(GLenum internal_fmt, int w, int h, GLenum filter_min, GLenum filter_mag, GLenum wrap, bool mipmaps) {
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(internal_fmt), w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(filter_min));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(filter_mag));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, static_cast<GLint>(wrap));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, static_cast<GLint>(wrap));
    if (mipmaps) {
        glGenerateMipmap(GL_TEXTURE_2D);
    }
    return tex;
}

bool ensureOceanProgram() {
    OceanGlState& st = oceanGl();
    if (st.program != 0) {
        return true;
    }
    if (st.attempted_init) {
        return false;
    }
    st.attempted_init = true;

    const std::string ocean_fs = std::string(kOceanFragmentShaderPart1) + "\n" + kOceanFragmentShaderPart2 + "\n" + kOceanFragmentShaderPart3;
    st.program       = linkProgram(kOceanVertexShader, ocean_fs.c_str(), "OceanSurface", true);
    st.prog_init     = linkProgram(kQuadVertexShader, kFftInitFragShader, "FftInit");
    st.prog_evolve   = linkProgram(kQuadVertexShader, kFftEvolveFragShader, "FftEvolve");
    st.prog_fft      = linkProgram(kQuadVertexShader, kFftStageFragShader, "FftStage");
    st.prog_assemble = linkProgram(kQuadVertexShader, kFftAssembleFragShader, "FftAssemble");

    if (!st.program || !st.prog_init || !st.prog_evolve || !st.prog_fft || !st.prog_assemble) {
        return false;
    }

    // OceanSurface uniform locations
    GLuint prog = st.program;
    st.u_modelview     = glGetUniformLocation(prog, "u_modelview");
    st.u_projection    = glGetUniformLocation(prog, "u_projection");
    st.u_time          = glGetUniformLocation(prog, "u_time");
    st.u_camera_pos    = glGetUniformLocation(prog, "u_camera_pos");
    st.u_anchor_xy     = glGetUniformLocation(prog, "u_anchor_xy");
    st.u_base_z        = glGetUniformLocation(prog, "u_base_z");
    st.u_wave_amp      = glGetUniformLocation(prog, "u_wave_amp");
    st.u_ocean_half    = glGetUniformLocation(prog, "u_ocean_half");
    st.u_wave_dir_rad  = glGetUniformLocation(prog, "u_wave_dir_rad");
    st.u_island_radius = glGetUniformLocation(prog, "u_island_radius");
    st.u_sun_dir       = glGetUniformLocation(prog, "u_sun_dir");
    st.u_sun_color     = glGetUniformLocation(prog, "u_sun_color");
    st.u_foam_scale    = glGetUniformLocation(prog, "u_foam_scale");
    st.u_shore_width   = glGetUniformLocation(prog, "u_shore_width");
    st.u_opacity       = glGetUniformLocation(prog, "u_opacity");
    st.u_reflectivity  = glGetUniformLocation(prog, "u_reflectivity");
    st.u_water_hue     = glGetUniformLocation(prog, "u_water_hue");
    st.u_sky_sync      = glGetUniformLocation(prog, "u_sky_sync");
    st.u_glass_sea     = glGetUniformLocation(prog, "u_glass_sea");
    st.u_seabed        = glGetUniformLocation(prog, "u_seabed");
    st.u_water_mode    = glGetUniformLocation(prog, "u_water_mode");
    st.u_deep_color    = glGetUniformLocation(prog, "u_deep_color");
    st.u_shallow_color = glGetUniformLocation(prog, "u_shallow_color");
    st.u_zenith_color  = glGetUniformLocation(prog, "u_zenith_color");
    st.u_horizon_color = glGetUniformLocation(prog, "u_horizon_color");
    for (int c = 0; c < kFftCascades; ++c) {
        char dname[16], sname[16];
        std::snprintf(dname, sizeof(dname), "u_disp%d", c);
        std::snprintf(sname, sizeof(sname), "u_slope%d", c);
        st.u_disp[c] = glGetUniformLocation(prog, dname);
        st.u_slope[c] = glGetUniformLocation(prog, sname);
    }
    st.u_glb_height     = glGetUniformLocation(prog, "u_glb_height");
    st.u_has_glb_height = glGetUniformLocation(prog, "u_has_glb_height");
    st.u_glb_bounds     = glGetUniformLocation(prog, "u_glb_bounds");
    st.u_flowmap        = glGetUniformLocation(prog, "u_flowmap");
    st.u_has_flowmap    = glGetUniformLocation(prog, "u_has_flowmap");
    st.u_planar_refl    = glGetUniformLocation(prog, "u_planar_refl");
    st.u_has_planar_refl = glGetUniformLocation(prog, "u_has_planar_refl");
    st.u_viewport_size  = glGetUniformLocation(prog, "u_viewport_size");

    // FFT uniform locations
    st.init_uSpecA0  = glGetUniformLocation(st.prog_init, "uSpecA[0]");
    st.init_uSpecA1  = glGetUniformLocation(st.prog_init, "uSpecA[1]");
    st.init_uSpecB0  = glGetUniformLocation(st.prog_init, "uSpecB[0]");
    st.init_uSpecB1  = glGetUniformLocation(st.prog_init, "uSpecB[1]");
    st.init_uLength  = glGetUniformLocation(st.prog_init, "uLength");
    st.init_uCut     = glGetUniformLocation(st.prog_init, "uCut");
    st.init_uCapFade = glGetUniformLocation(st.prog_init, "uCapFade");
    st.init_uSeed    = glGetUniformLocation(st.prog_init, "uSeed");

    st.evo_uH0     = glGetUniformLocation(st.prog_evolve, "uH0");
    st.evo_uLength = glGetUniformLocation(st.prog_evolve, "uLength");
    st.evo_uTime   = glGetUniformLocation(st.prog_evolve, "uTime");

    st.fft_uIn0      = glGetUniformLocation(st.prog_fft, "uIn0");
    st.fft_uIn1      = glGetUniformLocation(st.prog_fft, "uIn1");
    st.fft_uSub      = glGetUniformLocation(st.prog_fft, "uSub");
    st.fft_uVertical = glGetUniformLocation(st.prog_fft, "uVertical");

    st.asm_uIn0          = glGetUniformLocation(st.prog_assemble, "uIn0");
    st.asm_uIn1          = glGetUniformLocation(st.prog_assemble, "uIn1");
    st.asm_uPrev         = glGetUniformLocation(st.prog_assemble, "uPrev");
    st.asm_uCascade      = glGetUniformLocation(st.prog_assemble, "uCascade");
    st.asm_uLambda       = glGetUniformLocation(st.prog_assemble, "uLambda");
    st.asm_uDt           = glGetUniformLocation(st.prog_assemble, "uDt");
    st.asm_uFoamRecovery = glGetUniformLocation(st.prog_assemble, "uFoamRecovery");

    // Save current GL bindings before creating textures/FBOs/VAOs
    GLint prev_vao = 0, prev_array_buf = 0, prev_elem_buf = 0, prev_fbo = 0, prev_tex = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_array_buf);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prev_elem_buf);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);

    // Create 4-cascade FFT textures (256 x 1024 atlas + 256 x 256 mipmapped outputs)
    const int atlas_h = kFftN * kFftCascades;
    st.h0_tex      = createTexture2D(GL_RGBA32F, kFftN, atlas_h, GL_NEAREST, GL_NEAREST, GL_CLAMP_TO_EDGE, false);
    st.ping_tex[0] = createTexture2D(GL_RGBA16F, kFftN, atlas_h, GL_NEAREST, GL_NEAREST, GL_CLAMP_TO_EDGE, false);
    st.ping_tex[1] = createTexture2D(GL_RGBA16F, kFftN, atlas_h, GL_NEAREST, GL_NEAREST, GL_CLAMP_TO_EDGE, false);
    st.pong_tex[0] = createTexture2D(GL_RGBA16F, kFftN, atlas_h, GL_NEAREST, GL_NEAREST, GL_CLAMP_TO_EDGE, false);
    st.pong_tex[1] = createTexture2D(GL_RGBA16F, kFftN, atlas_h, GL_NEAREST, GL_NEAREST, GL_CLAMP_TO_EDGE, false);

    for (int c = 0; c < kFftCascades; ++c) {
        for (int p = 0; p < 2; ++p) {
            st.disp_tex[c][p]  = createTexture2D(GL_RGBA16F, kFftN, kFftN, GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR, GL_REPEAT, true);
            st.slope_tex[c][p] = createTexture2D(GL_RGBA16F, kFftN, kFftN, GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR, GL_REPEAT, true);
        }
    }

    glGenFramebuffers(1, &st.fbo_h0);
    glGenFramebuffers(1, &st.fbo_fft);
    glGenFramebuffers(1, &st.fbo_out);
    glGenVertexArrays(1, &st.fft_vao);

    // Clear initial displacement textures so turb = 1.0 (no foam on frame 0)
    GLfloat prev_clear[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    glGetFloatv(GL_COLOR_CLEAR_VALUE, prev_clear);
    glBindFramebuffer(GL_FRAMEBUFFER, st.fbo_out);
    for (int c = 0; c < kFftCascades; ++c) {
        for (int p = 0; p < 2; ++p) {
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, st.disp_tex[c][p], 0);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, st.slope_tex[c][p], 0);
            static const GLenum bufs2[2] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
            glDrawBuffers(2, bufs2);
            glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
        }
    }
    glClearColor(prev_clear[0], prev_clear[1], prev_clear[2], prev_clear[3]);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_tex));

    // Pre-build 192x192 cubic-warped ocean grid [-1, 1]^2 for crisp FFT swells & shore detail
    constexpr int kGrid = 192;
    std::vector<float> verts;
    verts.reserve(kGrid * kGrid * 3);
    for (int y = 0; y < kGrid; ++y) {
        const float sv = (static_cast<float>(y) / static_cast<float>(kGrid - 1)) * 2.0f - 1.0f;
        const float wy = sv * (0.04f + 0.96f * sv * sv);
        for (int x = 0; x < kGrid; ++x) {
            const float su = (static_cast<float>(x) / static_cast<float>(kGrid - 1)) * 2.0f - 1.0f;
            const float wx = su * (0.04f + 0.96f * su * su);
            verts.push_back(wx);
            verts.push_back(wy);
            verts.push_back(0.0f);
        }
    }

    std::vector<GLuint> indices;
    indices.reserve((kGrid - 1) * (kGrid - 1) * 6);
    for (int y = 0; y + 1 < kGrid; ++y) {
        for (int x = 0; x + 1 < kGrid; ++x) {
            const GLuint i0 = static_cast<GLuint>(y * kGrid + x);
            const GLuint i1 = i0 + 1;
            const GLuint i2 = static_cast<GLuint>((y + 1) * kGrid + x);
            const GLuint i3 = i2 + 1;
            indices.push_back(i0);
            indices.push_back(i1);
            indices.push_back(i2);
            indices.push_back(i1);
            indices.push_back(i3);
            indices.push_back(i2);
        }
    }
    st.index_count = static_cast<GLsizei>(indices.size());

    glGenVertexArrays(1, &st.vao);
    glBindVertexArray(st.vao);

    glGenBuffers(1, &st.vbo);
    glBindBuffer(GL_ARRAY_BUFFER, st.vbo);
    glBufferData(GL_ARRAY_BUFFER, verts.size() * sizeof(float), verts.data(), GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), nullptr);

    glGenBuffers(1, &st.ebo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, st.ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, indices.size() * sizeof(GLuint), indices.data(), GL_STATIC_DRAW);

    // Restore SL's global Core-Profile VAO and buffer bindings!
    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prev_array_buf));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(prev_elem_buf));
    LL_INFOS("InRealm") << "Initialized Ultra-Water 4-Cascade GPU Stockham FFT Ocean simulator." << LL_ENDL;
    return true;
}

void updateFftOcean(double elapsed_seconds, float speed_scale) {
    OceanGlState& st = oceanGl();
    if (!st.program || !st.prog_init) {
        return;
    }

    float dt = 0.016f;
    if (st.last_sim_time >= 0.0) {
        dt = static_cast<float>(std::clamp(elapsed_seconds - st.last_sim_time, 0.001, 0.05));
    }
    st.last_sim_time = elapsed_seconds;
    dt *= std::clamp(speed_scale, 0.1f, 3.0f);
    const float sim_time = static_cast<float>(std::fmod(elapsed_seconds * std::clamp(speed_scale, 0.1f, 3.0f), static_cast<double>(kFftLoopSeconds)));

    // Save SL GL state completely before running offscreen FBO passes
    GLint prev_fbo = 0, prev_prog = 0, prev_vao = 0, prev_active = 0;
    GLint prev_vp[4] = {0, 0, 0, 0};
    GLint prev_tex[3] = {0, 0, 0};
    GLboolean prev_mask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glGetIntegerv(GL_VIEWPORT, prev_vp);
    glGetBooleanv(GL_COLOR_WRITEMASK, prev_mask);
    for (int i = 0; i < 3; ++i) {
        glActiveTexture(GL_TEXTURE0 + i);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex[i]);
    }

    const GLboolean was_depth   = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean was_blend   = glIsEnabled(GL_BLEND);
    const GLboolean was_cull    = glIsEnabled(GL_CULL_FACE);
    const GLboolean was_scissor = glIsEnabled(GL_SCISSOR_TEST);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindVertexArray(st.fft_vao);

    constexpr int atlas_h = kFftN * kFftCascades;
    static const GLenum bufs1[1] = { GL_COLOR_ATTACHMENT0 };
    static const GLenum bufs2[2] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };

    // 1. Initialize JONSWAP + directional h0 spectrum once
    if (!st.h0_ready) {
        st.h0_ready = true;
        auto jonswap = [](float wind_speed, float fetch_km) {
            const float fetch = fetch_km * 1000.0f;
            const float alpha = 0.076f * std::pow((9.81f * fetch) / (wind_speed * wind_speed), -0.22f);
            const float peak_w = 22.0f * std::pow((wind_speed * fetch) / (9.81f * 9.81f), -0.33f);
            return std::pair<float, float>(alpha, peak_w);
        };
        const auto wind = jonswap(9.0f, 120.0f);
        const auto swell = jonswap(7.0f, 900.0f);
        const float deg2rad = 3.14159265359f / 180.0f;
        const float two_pi = 6.28318530718f;

        glBindFramebuffer(GL_FRAMEBUFFER, st.fbo_h0);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, st.h0_tex, 0);
        glDrawBuffers(1, bufs1);
        glViewport(0, 0, kFftN, atlas_h);

        glUseProgram(st.prog_init);
        glUniform4f(st.init_uSpecA0, 0.85f, 20.0f * deg2rad, 0.85f, 0.25f);
        glUniform4f(st.init_uSpecB0, wind.first, wind.second, 3.3f, 0.04f);
        glUniform4f(st.init_uSpecA1, 0.52f, -15.0f * deg2rad, 1.0f, 1.0f);
        glUniform4f(st.init_uSpecB1, swell.first, swell.second, 3.3f, 0.04f);
        glUniform4f(st.init_uLength, kCascadeLengths[0], kCascadeLengths[1], kCascadeLengths[2], kCascadeLengths[3]);
        glUniform4f(st.init_uCut,
                    (two_pi / kCascadeLengths[1]) * 6.0f,
                    (two_pi / kCascadeLengths[2]) * 6.0f,
                    (two_pi / kCascadeLengths[3]) * 6.0f,
                    0.0f);
        glUniform1f(st.init_uCapFade, 0.08f);
        glUniform1ui(st.init_uSeed, 1337u);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }

    // 2. Evolve time spectrum -> ping_tex[0..1]
    glBindFramebuffer(GL_FRAMEBUFFER, st.fbo_fft);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, st.ping_tex[0], 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, st.ping_tex[1], 0);
    glDrawBuffers(2, bufs2);
    glViewport(0, 0, kFftN, atlas_h);

    glUseProgram(st.prog_evolve);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, st.h0_tex);
    glUniform1i(st.evo_uH0, 0);
    glUniform4f(st.evo_uLength, kCascadeLengths[0], kCascadeLengths[1], kCascadeLengths[2], kCascadeLengths[3]);
    glUniform1f(st.evo_uTime, sim_time);
    glDrawArrays(GL_TRIANGLES, 0, 3);

    // 3. 16-stage Stockham Radix-2 IFFT (horizontal + vertical)
    GLuint* src = st.ping_tex;
    GLuint* dst = st.pong_tex;
    glUseProgram(st.prog_fft);
    glUniform1i(st.fft_uIn0, 0);
    glUniform1i(st.fft_uIn1, 1);

    for (int dir = 0; dir < 2; ++dir) {
        glUniform1i(st.fft_uVertical, dir);
        for (int s = 1; s <= kFftLogN; ++s) {
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst[0], 0);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, dst[1], 0);
            glDrawBuffers(2, bufs2);

            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, src[0]);
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, src[1]);
            glUniform1i(st.fft_uSub, 1 << s);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            std::swap(src, dst);
        }
    }

    // 4. Assemble each cascade -> disp_tex & slope_tex + mipmaps
    const int next_parity = st.parity ^ 1;
    glBindFramebuffer(GL_FRAMEBUFFER, st.fbo_out);
    glViewport(0, 0, kFftN, kFftN);
    glUseProgram(st.prog_assemble);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, src[0]);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, src[1]);
    glUniform1i(st.asm_uIn0, 0);
    glUniform1i(st.asm_uIn1, 1);
    glUniform1i(st.asm_uPrev, 2);
    glUniform1f(st.asm_uLambda, 0.68f);
    glUniform1f(st.asm_uDt, dt);
    glUniform1f(st.asm_uFoamRecovery, 0.70f);

    for (int c = 0; c < kFftCascades; ++c) {
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, st.disp_tex[c][next_parity], 0);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, st.slope_tex[c][next_parity], 0);
        glDrawBuffers(2, bufs2);

        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, st.disp_tex[c][st.parity]);
        glUniform1i(st.asm_uCascade, c);
        glDrawArrays(GL_TRIANGLES, 0, 3);

        glBindTexture(GL_TEXTURE_2D, st.disp_tex[c][next_parity]);
        glGenerateMipmap(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, st.slope_tex[c][next_parity]);
        glGenerateMipmap(GL_TEXTURE_2D);
    }
    st.parity = next_parity;

    // Restore SL GL state
    if (was_depth)   glEnable(GL_DEPTH_TEST);
    if (was_blend)   glEnable(GL_BLEND);
    if (was_cull)    glEnable(GL_CULL_FACE);
    if (was_scissor) glEnable(GL_SCISSOR_TEST);
    glColorMask(prev_mask[0], prev_mask[1], prev_mask[2], prev_mask[3]);
    glViewport(prev_vp[0], prev_vp[1], prev_vp[2], prev_vp[3]);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));
    for (int i = 0; i < 3; ++i) {
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_tex[i]));
    }
    glActiveTexture(static_cast<GLenum>(prev_active));
    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glUseProgram(static_cast<GLuint>(prev_prog));
}

void renderOpaqueSeabed(const WaterLayerSpec& water, float ocean_half_x, float ocean_half_y, float base_z) {
    if (!gUIProgram.mProgramObject) {
        return;
    }

    // Raised, sunlit sandy seabed clearly visible when water opacity is lowered!
    const float cx = water.anchor_position[0];
    const float cy = water.anchor_position[1];
    const float r_inner = std::max(water.size_meters[0], water.size_meters[1]) * 0.95f;
    const float bed_z_deep = base_z - 16.0f;
    const float bed_z_shelf = base_z - 7.5f;

    const LLColor4U sand_col(LLColor4(0.46f, 0.42f, 0.30f, 1.0f));
    const LLColor4U shallow_bed_col(LLColor4(0.24f, 0.38f, 0.36f, 1.0f));
    const LLColor4U deep_bed_col(LLColor4(0.04f, 0.14f, 0.24f, 1.0f));

    LLGLState blend_state(GL_BLEND, GL_FALSE);
    LLGLState cull_state(GL_CULL_FACE, GL_FALSE);
    LLGLDepthTest depth_test(GL_TRUE, GL_TRUE, GL_LEQUAL);
    gGL.setColorMask(true, false);

    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.pushMatrix();
    gGL.loadMatrix(gGLModelView);

    gUIProgram.bind();
    if (LLViewerFetchedTexture::sWhiteImagep.notNull()) {
        gGL.getTexUnit(0)->bind(LLViewerFetchedTexture::sWhiteImagep, true);
    } else {
        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
    }

    gGL.begin(LLRender::TRIANGLES);
    // Outer deep ocean floor quad (1024m x 1024m)
    const float x0 = cx - ocean_half_x, x1 = cx + ocean_half_x;
    const float y0 = cy - ocean_half_y, y1 = cy + ocean_half_y;
    const float floor_tris[6][2] = {{x0, y0}, {x1, y0}, {x0, y1}, {x1, y0}, {x1, y1}, {x0, y1}};
    for (const auto& pt : floor_tris) {
        gGL.color4ubv(deep_bed_col.mV);
        gGL.texCoord2f(0.5f, 0.5f);
        gGL.vertex3f(pt[0], pt[1], bed_z_deep);
    }

    // Mid-depth sandy/teal shelf around the island
    constexpr int kRings = 16;
    constexpr float kTwoPi = 6.2831853f;
    for (int i = 0; i < kRings; ++i) {
        const float a0 = (static_cast<float>(i) / static_cast<float>(kRings)) * kTwoPi;
        const float a1 = (static_cast<float>(i + 1) / static_cast<float>(kRings)) * kTwoPi;
        const float ox0 = cx + std::cos(a0) * r_inner * 2.2f;
        const float oy0 = cy + std::sin(a0) * r_inner * 2.2f;
        const float ox1 = cx + std::cos(a1) * r_inner * 2.2f;
        const float oy1 = cy + std::sin(a1) * r_inner * 2.2f;
        const float ix0 = cx + std::cos(a0) * r_inner * 0.55f;
        const float iy0 = cy + std::sin(a0) * r_inner * 0.55f;
        const float ix1 = cx + std::cos(a1) * r_inner * 0.55f;
        const float iy1 = cy + std::sin(a1) * r_inner * 0.55f;

        // Inner sunlit sandy disc under island
        gGL.color4ubv(sand_col.mV);       gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3f(cx, cy, bed_z_shelf);
        gGL.color4ubv(sand_col.mV);       gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3f(ix0, iy0, bed_z_shelf - 0.4f);
        gGL.color4ubv(sand_col.mV);       gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3f(ix1, iy1, bed_z_shelf - 0.4f);

        // Sloped transition from sand -> teal shelf -> deep floor
        gGL.color4ubv(sand_col.mV);        gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3f(ix0, iy0, bed_z_shelf - 0.4f);
        gGL.color4ubv(shallow_bed_col.mV); gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3f(ox0, oy0, bed_z_deep + 0.5f);
        gGL.color4ubv(sand_col.mV);        gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3f(ix1, iy1, bed_z_shelf - 0.4f);

        gGL.color4ubv(sand_col.mV);        gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3f(ix1, iy1, bed_z_shelf - 0.4f);
        gGL.color4ubv(shallow_bed_col.mV); gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3f(ox0, oy0, bed_z_deep + 0.5f);
        gGL.color4ubv(shallow_bed_col.mV); gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3f(ox1, oy1, bed_z_deep + 0.5f);
    }
    gGL.end();

    gGL.flush();
    gUIProgram.unbind();
    gGL.popMatrix();
    gGL.setColorMask(true, true);
}

} // namespace

void InRealmWaterRenderer::upsertWaterLayer(const WaterLayerSpec& spec) {
    for (auto& existing : layers_) {
        if (existing.scene_id == spec.scene_id) {
            existing = spec;
            return;
        }
    }
    layers_.push_back(spec);
}

void InRealmWaterRenderer::removeWaterLayer(const std::string& scene_id) {
    layers_.erase(
        std::remove_if(layers_.begin(), layers_.end(),
                       [&](const WaterLayerSpec& w) { return w.scene_id == scene_id; }),
        layers_.end()
    );
}

void InRealmWaterRenderer::clearAll() {
    layers_.clear();
}

bool InRealmWaterRenderer::primaryWaterLevelZ(float& out_z) const {
    if (layers_.empty()) {
        return false;
    }
    out_z = layers_.front().anchor_position[2] +
            layers_.front().local_water_level_offset +
            liveOceanTuning().water_level_offset;
    return true;
}

void InRealmWaterRenderer::renderWaterLayers(double elapsed_seconds, const std::array<float, 3>& camera_pos) {
    if (layers_.empty()) {
        setInRealmGlbWaterLevelZ(-1e5f);
        return;
    }
    setInRealmGlbWaterLevelZ(
        layers_.front().anchor_position[2] +
        layers_.front().local_water_level_offset +
        liveOceanTuning().water_level_offset);

    LLVector3 sun_dir(0.45f, 0.35f, 0.82f);
    LLColor4 sun_diffuse(1.0f, 0.96f, 0.90f, 1.0f);
    if (LLSettingsSky::ptr_t sky = LLEnvironment::instance().getCurrentSky()) {
        sun_dir = sky->getSunDirection();
        sun_diffuse = LLColor4(sky->getSunDiffuse(), 1.0f);
    }
    if (sun_dir.magVecSquared() > 1e-6f) {
        sun_dir.normVec();
    } else {
        sun_dir.setVec(0.45f, 0.35f, 0.82f);
        sun_dir.normVec();
    }

    const float t = static_cast<float>(elapsed_seconds);

    // Opaque flat seabed plane disabled: near-shore seabed is now rendered smoothly in the water shader up to Seabed Range (m).

    if (!ensureOceanProgram()) {
        return;
    }

    const LiveOceanTuning& tune = liveOceanTuning();
    updateFftOcean(elapsed_seconds, tune.wave_speed);

    OceanGlState& st = oceanGl();
    LLGLState blend_state(GL_BLEND, GL_TRUE);
    LLGLState cull_state(GL_CULL_FACE, GL_FALSE);
    gGL.setSceneBlendType(LLRender::BT_ALPHA);
    LLGLDepthTest depth_test(GL_TRUE, GL_FALSE, GL_LEQUAL);
    // Keep alpha/glow buffer untouched in SL HDR pipeline!
    gGL.setColorMask(true, false);

    gGL.flush();
    GLint prev_prog = 0;
    GLint prev_vao = 0;
    GLint prev_array_buf = 0;
    GLint prev_elem_buf = 0;
    GLint prev_active_tex = 0;
    GLint prev_tex[11] = {};
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_array_buf);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prev_elem_buf);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active_tex);
    for (int i = 0; i < 11; ++i) {
        glActiveTexture(GL_TEXTURE0 + i);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex[i]);
    }

    glUseProgram(st.program);
    glBindVertexArray(st.vao);

    // Bind 4-cascade FFT displacement (units 0..3) and slope (units 4..7) textures
    for (int c = 0; c < kFftCascades; ++c) {
        glActiveTexture(GL_TEXTURE0 + c);
        glBindTexture(GL_TEXTURE_2D, st.disp_tex[c][st.parity]);
        glUniform1i(st.u_disp[c], c);

        glActiveTexture(GL_TEXTURE4 + c);
        glBindTexture(GL_TEXTURE_2D, st.slope_tex[c][st.parity]);
        glUniform1i(st.u_slope[c], 4 + c);
    }

    // Bind optional top-down GLB heightmap (unit 8) for water exclusion & shoreline contact foam
    if (st.glb_height_tex != 0 && st.glb_half_extent > 1.0f) {
        glActiveTexture(GL_TEXTURE8);
        glBindTexture(GL_TEXTURE_2D, st.glb_height_tex);
        glUniform1i(st.u_glb_height, 8);
        glUniform1i(st.u_has_glb_height, 1);
        glUniform3f(st.u_glb_bounds, st.glb_center_x, st.glb_center_y, st.glb_half_extent);
    } else {
        glUniform1i(st.u_has_glb_height, 0);
        glUniform3f(st.u_glb_bounds, 0.0f, 0.0f, 1.0f);
    }

    // Upload or clear optional custom water/flowmap.png on GL thread
    if (st.clear_custom_flowmap) {
        if (st.custom_flowmap_tex != 0) {
            glDeleteTextures(1, &st.custom_flowmap_tex);
            st.custom_flowmap_tex = 0;
        }
        st.clear_custom_flowmap = false;
    }
    if (st.has_pending_custom_flowmap && !st.pending_flowmap_rgb.empty() && st.pending_flowmap_w > 0 && st.pending_flowmap_h > 0) {
        if (st.custom_flowmap_tex == 0) {
            glGenTextures(1, &st.custom_flowmap_tex);
        }
        glActiveTexture(GL_TEXTURE9);
        glBindTexture(GL_TEXTURE_2D, st.custom_flowmap_tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, st.pending_flowmap_w, st.pending_flowmap_h, 0, GL_RGB, GL_UNSIGNED_BYTE, st.pending_flowmap_rgb.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        st.has_pending_custom_flowmap = false;
        st.pending_flowmap_rgb.clear();
    }
    const GLuint active_flow_tex = (st.custom_flowmap_tex != 0) ? st.custom_flowmap_tex : st.auto_flowmap_tex;
    if (active_flow_tex != 0) {
        glActiveTexture(GL_TEXTURE9);
        glBindTexture(GL_TEXTURE_2D, active_flow_tex);
        glUniform1i(st.u_flowmap, 9);
        glUniform1i(st.u_has_flowmap, 1);
    } else {
        glUniform1i(st.u_has_flowmap, 0);
    }

    if (st.planar_refl_tex != 0 && st.planar_vp_w > 0 && st.planar_vp_h > 0) {
        glActiveTexture(GL_TEXTURE10);
        glBindTexture(GL_TEXTURE_2D, st.planar_refl_tex);
        glUniform1i(st.u_planar_refl, 10);
        glUniform1i(st.u_has_planar_refl, 1);
        glUniform2f(st.u_viewport_size, static_cast<float>(st.planar_vp_w), static_cast<float>(st.planar_vp_h));
    } else {
        glUniform1i(st.u_has_planar_refl, 0);
        glUniform2f(st.u_viewport_size, 1.0f, 1.0f);
    }

    glUniform1f(st.u_time, t * tune.wave_speed);
    glUniform3f(st.u_camera_pos, camera_pos[0], camera_pos[1], camera_pos[2]);
    if (tune.has_custom_env) {
        glUniform3f(st.u_sun_dir, tune.sun_dir[0], tune.sun_dir[1], tune.sun_dir[2]);
        glUniform3f(st.u_sun_color, tune.sun_rgb[0], tune.sun_rgb[1], tune.sun_rgb[2]);
    } else {
        glUniform3f(st.u_sun_dir, sun_dir.mV[VX], sun_dir.mV[VY], sun_dir.mV[VZ]);
        glUniform3f(st.u_sun_color,
                    std::clamp(sun_diffuse.mV[VRED], 0.55f, 1.0f),
                    std::clamp(sun_diffuse.mV[VGREEN], 0.50f, 0.96f),
                    std::clamp(sun_diffuse.mV[VBLUE], 0.45f, 0.92f));
    }
    glUniform1f(st.u_foam_scale, tune.foam_scale);
    glUniform1f(st.u_wave_dir_rad, (tune.wave_dir_deg - 20.0f) * 3.1415926535f / 180.0f);
    glUniform1f(st.u_shore_width, tune.shore_width);
    glUniform1f(st.u_opacity, tune.opacity);
    glUniform1f(st.u_reflectivity, tune.reflectivity);
    glUniform1f(st.u_water_hue, tune.water_hue);
    glUniform1f(st.u_sky_sync, tune.sky_color_sync);
    glUniform1f(st.u_glass_sea, tune.glass_sea);
    glUniform1f(st.u_seabed, tune.seabed_enabled);
    glUniform1i(st.u_water_mode, tune.water_mode);
    glUniform3f(st.u_deep_color, tune.deep_rgb[0], tune.deep_rgb[1], tune.deep_rgb[2]);
    glUniform3f(st.u_shallow_color, tune.shallow_rgb[0], tune.shallow_rgb[1], tune.shallow_rgb[2]);
    glUniform3f(st.u_zenith_color, tune.zenith_rgb[0], tune.zenith_rgb[1], tune.zenith_rgb[2]);
    glUniform3f(st.u_horizon_color, tune.horizon_rgb[0], tune.horizon_rgb[1], tune.horizon_rgb[2]);
    glUniformMatrix4fv(st.u_projection, 1, GL_FALSE, gGLProjection);

    // Never apply negative slope-scaled polygon offset on a grazing water plane:
    // near the horizon ∂z/∂y diverges, pulling water tens to hundreds of meters forward
    // and punching crisp horizontal bright strips through distant mountain bases.
    const GLboolean prev_poly_off = glIsEnabled(GL_POLYGON_OFFSET_FILL);
    if (prev_poly_off) {
        glDisable(GL_POLYGON_OFFSET_FILL);
    }

    for (const auto& water : layers_) {
        const float ocean_half = std::max({water.size_meters[0] * 0.5f, water.size_meters[1] * 0.5f, 1536.0f});
        const float island_radius = std::max(water.size_meters[0], water.size_meters[1]) * 0.48f;
        const float base_z = water.anchor_position[2] + water.local_water_level_offset + tune.water_level_offset;

        glUniformMatrix4fv(st.u_modelview, 1, GL_FALSE, gGLModelView);
        glUniform2f(st.u_anchor_xy, water.anchor_position[0], water.anchor_position[1]);
        glUniform1f(st.u_base_z, base_z);
        glUniform1f(st.u_wave_amp, tune.wave_height);
        glUniform1f(st.u_ocean_half, ocean_half);
        glUniform1f(st.u_island_radius, island_radius);

        glDrawElements(GL_TRIANGLES, st.index_count, GL_UNSIGNED_INT, nullptr);
    }

    if (prev_poly_off) {
        glEnable(GL_POLYGON_OFFSET_FILL);
    }

    for (int i = 0; i < 11; ++i) {
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_tex[i]));
    }
    glActiveTexture(static_cast<GLenum>(prev_active_tex));
    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prev_array_buf));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(prev_elem_buf));
    glUseProgram(static_cast<GLuint>(prev_prog));
    gGL.setColorMask(true, true);
    gGL.setSceneBlendType(LLRender::BT_ALPHA);
}

void setGlbHeightmapForWater(unsigned int tex_id, float center_x, float center_y, float half_extent) {
    OceanGlState& st = oceanGl();
    st.glb_height_tex = static_cast<GLuint>(tex_id);
    st.glb_center_x = center_x;
    st.glb_center_y = center_y;
    st.glb_half_extent = half_extent;
}

void setPlanarReflectionForWater(unsigned int tex_id, int vp_w, int vp_h) {
    OceanGlState& st = oceanGl();
    st.planar_refl_tex = static_cast<GLuint>(tex_id);
    st.planar_vp_w = vp_w;
    st.planar_vp_h = vp_h;
}

void setAutoWaterFlowmap(unsigned int tex_id) {
    oceanGl().auto_flowmap_tex = static_cast<GLuint>(tex_id);
}

void setCustomWaterFlowmapRgb(const std::vector<uint8_t>& rgb_bytes, int w, int h) {
    OceanGlState& st = oceanGl();
    st.pending_flowmap_rgb = rgb_bytes;
    st.pending_flowmap_w = w;
    st.pending_flowmap_h = h;
    st.has_pending_custom_flowmap = true;
    st.clear_custom_flowmap = false;
}

void clearCustomWaterFlowmap() {
    OceanGlState& st = oceanGl();
    st.has_pending_custom_flowmap = false;
    st.pending_flowmap_rgb.clear();
    st.clear_custom_flowmap = true;
}

} // namespace hybridworld::inrealm
