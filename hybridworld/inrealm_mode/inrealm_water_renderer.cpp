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
#include <string>

namespace hybridworld::inrealm {

struct LiveOceanTuning {
    float wave_height = 0.48f;
    float wave_speed = 1.05f;
    float foam_scale = 1.25f;
    float shore_width = 1.0f;
    float opacity = 0.94f;
    float reflectivity = 0.92f;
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
        t.wave_height = 0.10f; t.wave_speed = 0.68f; t.foam_scale = 0.35f;
        t.deep_rgb[0] = 0.020f; t.deep_rgb[1] = 0.133f; t.deep_rgb[2] = 0.173f;
        t.shallow_rgb[0] = 0.078f; t.shallow_rgb[1] = 0.459f; t.shallow_rgb[2] = 0.439f;
    } else if (preset == "river") {
        t.wave_height = 0.22f; t.wave_speed = 1.45f; t.foam_scale = 0.90f;
        t.deep_rgb[0] = 0.027f; t.deep_rgb[1] = 0.157f; t.deep_rgb[2] = 0.200f;
        t.shallow_rgb[0] = 0.102f; t.shallow_rgb[1] = 0.522f; t.shallow_rgb[2] = 0.486f;
    } else if (preset == "storm") {
        t.wave_height = 1.25f; t.wave_speed = 1.65f; t.foam_scale = 2.20f;
        t.deep_rgb[0] = 0.010f; t.deep_rgb[1] = 0.055f; t.deep_rgb[2] = 0.105f;
        t.shallow_rgb[0] = 0.035f; t.shallow_rgb[1] = 0.210f; t.shallow_rgb[2] = 0.260f;
    } else if (preset == "ultra") {
        // Ultra-Water 4-Cascade Spectral Ocean Scene Preset
        t.wave_height = 0.72f; t.wave_speed = 1.15f; t.foam_scale = 1.45f;
        t.shore_width = 1.35f; t.opacity = 0.94f; t.reflectivity = 1.05f;
        t.deep_rgb[0] = 0.008f; t.deep_rgb[1] = 0.082f; t.deep_rgb[2] = 0.165f;
        t.shallow_rgb[0] = 0.032f; t.shallow_rgb[1] = 0.460f; t.shallow_rgb[2] = 0.540f;
    } else {
        // Default: web3duvm ocean preset
        t.wave_height = 0.48f; t.wave_speed = 1.05f; t.foam_scale = 1.25f;
        t.deep_rgb[0] = 0.012f; t.deep_rgb[1] = 0.102f; t.deep_rgb[2] = 0.188f;
        t.shallow_rgb[0] = 0.043f; t.shallow_rgb[1] = 0.420f; t.shallow_rgb[2] = 0.478f;
    }
}

namespace {

const char* kOceanVertexShader = R"GLSL(
#version 150 core

in vec3 a_pos;

uniform mat4 u_modelview;
uniform mat4 u_projection;
uniform float u_time;
uniform vec2 u_anchor_xy;
uniform float u_base_z;
uniform float u_wave_amp;
uniform float u_wave_freq;
uniform vec2 u_flow_dir;
uniform float u_ocean_half;

out vec3 v_world_pos;
out vec3 v_normal;
out float v_elevation;
out float v_steepness;
out float v_jacobian;

void addSpectralWave(
    vec2 p,
    vec2 dir,
    float steepness,
    float wavelength,
    float speed,
    float phaseOffset,
    float time,
    float ampScale,
    inout vec3 disp,
    inout vec3 tangent,
    inout vec3 binormal
)
{
    vec2 d = normalize(dir);
    float k = 6.2831853 / max(wavelength, 0.25);
    float c = sqrt(9.81 / k) * speed;
    float f = k * (dot(d, p) - c * time) + phaseOffset;
    float a = (steepness / k) * ampScale;

    float sinF = sin(f);
    float cosF = cos(f);

    disp.x += d.x * (a * cosF);
    disp.y += d.y * (a * cosF);
    disp.z += a * sinF;

    tangent += vec3(
        -d.x * d.x * (steepness * ampScale * sinF),
        -d.x * d.y * (steepness * ampScale * sinF),
        d.x * (steepness * ampScale * cosF)
    );
    binormal += vec3(
        -d.x * d.y * (steepness * ampScale * sinF),
        -d.y * d.y * (steepness * ampScale * sinF),
        d.y * (steepness * ampScale * cosF)
    );
}

void main()
{
    vec2 world_xy = u_anchor_xy + a_pos.xy * u_ocean_half;
    float dist_norm = clamp(length(a_pos.xy), 0.0, 1.0);
    float amp_fade = 1.0 - smoothstep(0.32, 0.92, dist_norm);
    float amp_scale = clamp(u_wave_amp * 2.1, 0.25, 1.55) * amp_fade;
    float t = u_time * max(u_wave_freq * 0.72, 0.55);

    vec2 base_dir = normalize(u_flow_dir + vec2(0.001, 0.0));
    vec2 perp_dir = vec2(-base_dir.y, base_dir.x);

    vec3 disp = vec3(0.0);
    vec3 tangent = vec3(1.0, 0.0, 0.0);
    vec3 binormal = vec3(0.0, 1.0, 0.0);

    // 4-Cascade Non-Harmonic Spectral Ocean (Ultra-Water inspired: Long Swells -> Mid -> Cross-Chop -> Ripples)
    // Cascade 0: Long ocean swells
    addSpectralWave(world_xy, base_dir * 0.95 + perp_dir * 0.31,  0.14, 115.0, 0.92, 0.7, t, amp_scale, disp, tangent, binormal);
    addSpectralWave(world_xy, base_dir * 0.68 - perp_dir * 0.73,  0.12,  78.0, 0.96, 2.1, t, amp_scale, disp, tangent, binormal);
    // Cascade 1: Mid swells
    addSpectralWave(world_xy, base_dir * 0.88 - perp_dir * 0.47,  0.13,  42.0, 1.04, 4.3, t, amp_scale, disp, tangent, binormal);
    addSpectralWave(world_xy, base_dir * 0.38 + perp_dir * 0.92,  0.11,  29.0, 1.08, 1.4, t, amp_scale, disp, tangent, binormal);
    // Cascade 2: Cross-chop
    addSpectralWave(world_xy, -base_dir * 0.26 + perp_dir * 0.96, 0.10,  16.0, 1.18, 5.2, t, amp_scale, disp, tangent, binormal);
    addSpectralWave(world_xy, base_dir * 0.76 + perp_dir * 0.65,  0.09,  11.5, 1.24, 3.6, t, amp_scale, disp, tangent, binormal);
    // Cascade 3: Short wind waves
    addSpectralWave(world_xy, base_dir * 0.92 - perp_dir * 0.39,  0.07,   6.8, 1.38, 0.9, t, amp_scale, disp, tangent, binormal);
    addSpectralWave(world_xy, -base_dir * 0.58 - perp_dir * 0.81, 0.06,   4.2, 1.48, 2.8, t, amp_scale, disp, tangent, binormal);
    addSpectralWave(world_xy, base_dir * 0.18 + perp_dir * 0.98,  0.04,   2.7, 1.62, 5.9, t, amp_scale, disp, tangent, binormal);
    addSpectralWave(world_xy, -base_dir * 0.84 + perp_dir * 0.54, 0.03,   1.9, 1.75, 1.8, t, amp_scale, disp, tangent, binormal);

    // Analytical 2D Jacobian determinant of horizontal displacement (J < 1 => wave crest compression/folding!)
    float jacobian = tangent.x * binormal.y - tangent.y * binormal.x;

    vec3 p = vec3(world_xy + disp.xy, u_base_z + disp.z);
    v_world_pos = p;
    v_normal = normalize(cross(tangent, binormal));
    v_elevation = disp.z;
    v_steepness = clamp(length(disp.xy) / max(0.35, u_wave_amp * 2.5), 0.0, 1.5);
    v_jacobian = jacobian;

    gl_Position = u_projection * u_modelview * vec4(p, 1.0);
}
)GLSL";

const char* kOceanFragmentShader = R"GLSL(
#version 150 core

in vec3 v_world_pos;
in vec3 v_normal;
in float v_elevation;
in float v_steepness;
in float v_jacobian;

uniform float u_time;
uniform vec3 u_camera_pos;
uniform vec2 u_anchor_xy;
uniform float u_island_radius;
uniform float u_ocean_half;
uniform vec3 u_sun_dir;
uniform vec3 u_sun_color;
uniform float u_wave_freq;
uniform vec2 u_flow_dir;
uniform float u_foam_scale;
uniform float u_shore_width;
uniform float u_opacity;
uniform float u_reflectivity;
uniform vec3 u_deep_color;
uniform vec3 u_shallow_color;
uniform vec3 u_zenith_color;
uniform vec3 u_horizon_color;

out vec4 frag_color;

float hash21(vec2 p)
{
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

float valueNoise(vec2 p)
{
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash21(i);
    float b = hash21(i + vec2(1.0, 0.0));
    float c = hash21(i + vec2(0.0, 1.0));
    float d = hash21(i + vec2(1.0, 1.0));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

float fbm(vec2 p)
{
    float v = 0.0;
    float a = 0.5;
    mat2 rot = mat2(0.8, 0.6, -0.6, 0.8);
    for (int i = 0; i < 3; i++)
    {
        v += a * valueNoise(p);
        p = rot * p * 2.03 + vec2(13.1, 7.7);
        a *= 0.5;
    }
    return v;
}

// Soft feathery billowing sea foam (replaces sharp polygonal Voronoi spider-webs!)
float organicFoamPattern(vec2 p, float t)
{
    vec2 w1 = vec2(
        fbm(p * 0.22 + vec2(t * 0.12, -t * 0.09)),
        fbm(p * 0.22 + vec2(-t * 0.10, t * 0.13) + vec2(4.7, 2.3))
    );
    vec2 wp = p + (w1 - 0.5) * 3.6;

    // Soft cloudy surf froth at two natural scales
    float frothLarge = smoothstep(0.40, 0.80, fbm(wp * 0.42 + vec2(t * 0.16, -t * 0.11)));
    float frothMid   = smoothstep(0.36, 0.78, fbm(wp * 1.15 - vec2(t * 0.22, t * 0.16)));
    // Fine sparkling micro-bubbles (no hard polygon lines!)
    float microBubbles = smoothstep(0.60, 0.90, valueNoise(wp * 3.4 + vec2(t * 0.28, -t * 0.20)));

    return clamp(frothLarge * 0.58 + frothMid * 0.42 + microBubbles * 0.22, 0.0, 1.0);
}

float microWaveHeight(vec2 p, float t)
{
    float h = fbm(p * 0.42 + vec2(t * 0.34, -t * 0.22)) * 0.55;
    h += fbm(p * 0.96 + vec2(-t * 0.46, t * 0.38)) * 0.30;
    h += valueNoise(p * 2.15 + vec2(t * 0.62, t * 0.44)) * 0.15;
    return h;
}

// Refracted procedural sand ripples + pebbles + sunlight caustics (from web3duvm WaterSurface.tsx)
vec3 sampleSeabedAndCaustics(vec2 refractedUv, float t, float waterDepth)
{
    float ripple = sin(refractedUv.x * 1.65 + fbm(refractedUv * 0.42) * 3.8 + t * 0.35) * 0.5 + 0.5;
    vec3 sandA = vec3(0.42, 0.36, 0.26);
    vec3 sandB = vec3(0.54, 0.46, 0.34);
    vec3 sandCol = mix(sandA, sandB, ripple);

    float pebbles = valueNoise(refractedUv * 2.8);
    float pebbleMask = smoothstep(0.68, 0.88, pebbles);
    vec3 pebbleCol = vec3(0.24, 0.22, 0.20);
    vec3 bed = mix(sandCol, pebbleCol, pebbleMask * 0.50);

    float c1 = abs(sin(refractedUv.x * 0.95 + refractedUv.y * 0.72 + t * 1.25 + fbm(refractedUv * 0.45) * 3.2));
    float c2 = abs(sin(refractedUv.x * 0.72 - refractedUv.y * 1.02 - t * 1.05 + fbm(refractedUv * 0.45 + 4.1) * 3.0));
    float caustic = pow(1.0 - min(c1, c2), 4.0) * (1.0 - smoothstep(0.0, 0.90, waterDepth));
    return bed + vec3(0.45, 0.84, 0.82) * caustic * 0.55;
}

float threeLayerSparkle(vec2 p, float t)
{
    float l1 = valueNoise(p * 1.6 + vec2(t * 0.52, t * 0.31));
    float l2 = valueNoise(p * 2.4 + vec2(-t * 0.44, t * 0.48) + vec2(7.3, 2.1));
    float l3 = valueNoise(p * 3.5 + vec2(t * 0.29, -t * 0.61) + vec2(15.7, 9.4));
    return smoothstep(0.32, 0.58, l1 * l2 * l3);
}

vec3 evalSkyReflection(vec3 refl, vec3 sun_dir, vec3 sun_color, vec3 zenith_rgb, vec3 horizon_rgb)
{
    float elev = clamp(refl.z, 0.0, 1.0);
    vec3 sky = mix(horizon_rgb, zenith_rgb, pow(elev, 0.58));

    float sun_vis = smoothstep(-0.08, 0.08, sun_dir.z);
    float sun_dot = max(dot(refl, sun_dir), 0.0);
    float halo = pow(sun_dot, 22.0) * 0.28 + pow(sun_dot, 180.0) * 0.52;
    return sky + sun_color * halo * sun_vis;
}

void main()
{
    vec2 p = v_world_pos.xy;
    float t = u_time * max(u_wave_freq * 0.72, 0.55);
    float cam_dist = length(u_camera_pos - v_world_pos);
    float detail_fade = 1.0 - smoothstep(25.0, 140.0, cam_dist);

    vec2 base_dir = normalize(u_flow_dir + vec2(0.001, 0.0));
    vec2 flow_p = p - base_dir * (t * 0.45);

    // Distance from island center drives smooth coastal shallow -> deep transition
    float dist_island = length(p - u_anchor_xy);
    float inner_r = u_island_radius * 0.38;
    float outer_r = u_island_radius * 1.48;
    float water_depth = clamp((dist_island - inner_r) / max(outer_r - inner_r, 1.0), 0.0, 1.0);
    float coastal_zone = 1.0 - smoothstep(0.0, 0.52, water_depth);
    float horizon_fog = smoothstep(u_ocean_half * 0.28, u_ocean_half * 0.92, cam_dist);

    // 1. Dual-layer FBM micro-wave normal perturbation
    float eps = 0.14;
    float micro_h = microWaveHeight(flow_p, t);
    float hx = microWaveHeight(flow_p + vec2(eps, 0.0), t);
    float hy = microWaveHeight(flow_p + vec2(0.0, eps), t);
    vec2 surface_tilt = vec2((micro_h - hx) / eps, (micro_h - hy) / eps);
    float coastal_calm = mix(0.50, 1.0, smoothstep(0.0, 0.45, water_depth));
    float strength = 0.28 * (0.30 + 0.70 * detail_fade) * coastal_calm;
    vec3 micro_n = vec3(surface_tilt.x * strength, surface_tilt.y * strength, 0.0);

    vec3 N = normalize(v_normal + micro_n);
    vec3 V = normalize(u_camera_pos - v_world_pos);
    vec3 L = normalize(u_sun_dir);
    vec3 H = normalize(L + V);

    float ndotv = clamp(dot(N, V), 0.0, 1.0);
    float fresnel = clamp(0.02 + 0.98 * pow(1.0 - ndotv, 4.2), 0.02, 0.92);

    // 2. Coastal turquoise -> deep navy Beer-Lambert body + refracted seabed & caustics
    const vec3 coastal_aqua = vec3(0.08, 0.72, 0.76);
    const vec3 foam_rgb     = vec3(0.86, 0.92, 0.96);

    vec3 shallow_mix = mix(coastal_aqua, u_shallow_color, smoothstep(0.0, 0.35, water_depth));
    vec3 water_body = mix(shallow_mix, u_deep_color, smoothstep(0.18, 0.88, water_depth));

    // Differential-area refracted seabed + lens-focused caustics (Ultra-Water style)
    vec2 refracted_uv = p + surface_tilt * (0.38 + water_depth * 0.44);
    float wave_convergence = clamp(1.0 / max(0.35, 1.0 + (hx + hy - 2.0 * micro_h) * 22.0), 0.35, 2.2);
    vec3 seabed_col = sampleSeabedAndCaustics(refracted_uv, t, water_depth) * mix(1.0, wave_convergence, 0.35 * (1.0 - water_depth));
    float seabed_vis = (1.0 - smoothstep(0.04, 0.72, water_depth)) * (1.0 - fresnel * 0.52);
    water_body = mix(water_body, seabed_col * mix(vec3(1.0), coastal_aqua * 1.35, 0.35), seabed_vis * 0.86);

    // Backlit subsurface scattering (SSS) through Gerstner wave crests
    vec3 sss_dir = normalize(L + N * 0.45);
    float sss_back = pow(clamp(dot(V, -sss_dir), 0.0, 1.0), 3.0);
    float sss_crest = smoothstep(-0.08, 0.42, v_elevation) * (1.0 - coastal_zone * 0.40);
    water_body += mix(u_shallow_color, vec3(0.10, 0.82, 0.76), 0.55) * (sss_back * 0.75 + 0.24) * sss_crest * 0.56;

    // 3. Analytical Rayleigh sky reflection (locked to sky dome colors)
    vec3 R = reflect(-V, N);
    if (R.z < 0.02) R.z = 0.02;
    R = normalize(R);
    vec3 sky_refl = evalSkyReflection(R, L, u_sun_color, u_zenith_color, u_horizon_color);

    float sun_vis = smoothstep(-0.08, 0.08, L.z);
    float ndotl = max(dot(N, L), 0.0) * sun_vis;
    float sky_lum = dot(u_zenith_color, vec3(0.3, 0.59, 0.11));
    float ambient_base = mix(0.28, 0.62, clamp(sky_lum * 2.1, 0.0, 1.0));
    vec3 lit_body = water_body * (ambient_base + 0.44 * ndotl);
    float depth_refl_mod = mix(0.28, 1.0, smoothstep(0.05, 0.58, water_depth));
    float refl_mix = clamp((fresnel * 0.86 + 0.08) * depth_refl_mod * u_reflectivity, 0.0, 0.96);
    vec3 surface_color = mix(lit_body, sky_refl, refl_mix);

    // 4. Dual-lobe solar specular + 3-layer sliding peak sparkles
    float ndoth = max(dot(N, H), 0.0);
    float tight_glint = pow(ndoth, 300.0) * 1.05;
    float broad_sheen = pow(ndoth, 32.0) * 0.20;
    float sparkle_mask = threeLayerSparkle(flow_p * 0.62, t) * pow(max(dot(R, L), 0.0), 6.0) * detail_fade * 1.25;
    vec3 sun_spec = u_sun_color * (tight_glint + broad_sheen + sparkle_mask) * sun_vis * (1.0 - horizon_fog * 0.55) * mix(0.2, 1.4, clamp(u_reflectivity / 1.5, 0.0, 1.0));

    // 5. Soft feathery sea foam — INDEPENDENT Shore Foam & Open-Ocean Foam!
    float foam_noise = fbm(p * 0.34 + vec2(t * 0.16, -t * 0.12));
    float soft_froth = organicFoamPattern(p, t);
    float shore_span = clamp(0.16 + u_shore_width * 0.30, 0.04, 1.0);
    float warped_depth = clamp(water_depth + (foam_noise - 0.5) * 0.16, 0.0, 1.0);
    float shore_mask = (1.0 - smoothstep(0.0, shore_span, warped_depth)) * smoothstep(0.0, 0.03, water_depth);
    float wave_wash = smoothstep(0.35, 0.95, sin(warped_depth * 13.0 + t * 1.9 + foam_noise * 4.2) * 0.5 + 0.5);
    float shore_strength = clamp(u_shore_width, 0.0, 3.0);
    float coastal_foam = clamp(
        shore_mask * (soft_froth * 0.85 + wave_wash * soft_froth * 0.75) * clamp(shore_strength * 0.62, 0.0, 1.45),
        0.0, 0.96
    );

    // Open-ocean Jacobian wave-folding crest whitecaps (controlled SOLELY by Foam Scale slider!)
    float jacobian_fold = smoothstep(0.88, 0.36, v_jacobian);
    float crest_wave = max(jacobian_fold, smoothstep(0.22, 0.78, v_steepness * 1.2 + (micro_h - 0.38) * 0.70));
    float whitecap_foam = crest_wave * soft_froth * 1.15 * u_foam_scale;

    // Gentle wind-streaked sea foam across open water when foam_scale > 0.7
    float web_boost = clamp((u_foam_scale - 0.7) * 0.38, 0.0, 0.80);
    float open_foam = smoothstep(0.45, 0.82, fbm(flow_p * 0.30 + vec2(t * 0.16, -t * 0.10))) * soft_froth * web_boost;

    float total_foam = clamp(coastal_foam + whitecap_foam + open_foam, 0.0, 0.94);
    vec3 shaded_foam = vec3(0.95, 0.98, 1.0) * (max(ambient_base, 0.62) + 0.26 * ndotl);
    vec3 final_col = mix(surface_color + sun_spec, shaded_foam, total_foam);

    // 6. Seamless horizon fog into exact sky-dome horizon color (safe HDR range)
    final_col = mix(final_col, u_horizon_color, horizon_fog * 0.92);
    final_col = clamp(final_col, vec3(0.0), vec3(0.90));

    // User-tunable water opacity (opaque horizon blends seamlessly into sky mist)
    float alpha = mix(u_opacity * 0.72, u_opacity, smoothstep(0.05, 0.48, water_depth));
    alpha = max(alpha, total_foam * 0.94);
    alpha = mix(alpha, 1.0, horizon_fog);

    frag_color = vec4(final_col, alpha);
}
)GLSL";

struct OceanGlState {
    GLuint program = 0;
    GLuint vao = 0;
    GLuint vbo = 0;
    GLuint ebo = 0;
    GLsizei index_count = 0;
    bool attempted_init = false;

    GLint u_modelview = -1;
    GLint u_projection = -1;
    GLint u_time = -1;
    GLint u_camera_pos = -1;
    GLint u_anchor_xy = -1;
    GLint u_base_z = -1;
    GLint u_wave_amp = -1;
    GLint u_wave_freq = -1;
    GLint u_flow_dir = -1;
    GLint u_ocean_half = -1;
    GLint u_island_radius = -1;
    GLint u_sun_dir = -1;
    GLint u_sun_color = -1;
    GLint u_foam_scale = -1;
    GLint u_shore_width = -1;
    GLint u_opacity = -1;
    GLint u_reflectivity = -1;
    GLint u_deep_color = -1;
    GLint u_shallow_color = -1;
    GLint u_zenith_color = -1;
    GLint u_horizon_color = -1;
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

bool ensureOceanProgram() {
    OceanGlState& st = oceanGl();
    if (st.program != 0) {
        return true;
    }
    if (st.attempted_init) {
        return false;
    }
    st.attempted_init = true;

    GLuint vs = compileShaderStage(GL_VERTEX_SHADER, kOceanVertexShader, "VS");
    GLuint fs = compileShaderStage(GL_FRAGMENT_SHADER, kOceanFragmentShader, "FS");
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return false;
    }

    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glBindAttribLocation(prog, 0, "a_pos");
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint linked = GL_FALSE;
    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[1024] = {};
        glGetProgramInfoLog(prog, sizeof(log) - 1, nullptr, log);
        LL_WARNS("InRealm") << "Ocean shader link failed: " << log << LL_ENDL;
        glDeleteProgram(prog);
        return false;
    }

    st.program = prog;
    st.u_modelview     = glGetUniformLocation(prog, "u_modelview");
    st.u_projection    = glGetUniformLocation(prog, "u_projection");
    st.u_time          = glGetUniformLocation(prog, "u_time");
    st.u_camera_pos    = glGetUniformLocation(prog, "u_camera_pos");
    st.u_anchor_xy     = glGetUniformLocation(prog, "u_anchor_xy");
    st.u_base_z        = glGetUniformLocation(prog, "u_base_z");
    st.u_wave_amp      = glGetUniformLocation(prog, "u_wave_amp");
    st.u_wave_freq     = glGetUniformLocation(prog, "u_wave_freq");
    st.u_flow_dir      = glGetUniformLocation(prog, "u_flow_dir");
    st.u_ocean_half    = glGetUniformLocation(prog, "u_ocean_half");
    st.u_island_radius = glGetUniformLocation(prog, "u_island_radius");
    st.u_sun_dir       = glGetUniformLocation(prog, "u_sun_dir");
    st.u_sun_color     = glGetUniformLocation(prog, "u_sun_color");
    st.u_foam_scale    = glGetUniformLocation(prog, "u_foam_scale");
    st.u_shore_width   = glGetUniformLocation(prog, "u_shore_width");
    st.u_opacity       = glGetUniformLocation(prog, "u_opacity");
    st.u_reflectivity  = glGetUniformLocation(prog, "u_reflectivity");
    st.u_deep_color    = glGetUniformLocation(prog, "u_deep_color");
    st.u_shallow_color = glGetUniformLocation(prog, "u_shallow_color");
    st.u_zenith_color  = glGetUniformLocation(prog, "u_zenith_color");
    st.u_horizon_color = glGetUniformLocation(prog, "u_horizon_color");

    // Pre-build reusable unit ocean grid [-1, 1]^2 (128x128 cubic-warped for crisp Gerstner swells)
    constexpr int kGrid = 128;
    std::vector<float> verts;
    verts.reserve(kGrid * kGrid * 3);
    for (int y = 0; y < kGrid; ++y) {
        const float sv = (static_cast<float>(y) / static_cast<float>(kGrid - 1)) * 2.0f - 1.0f;
        const float wy = sv * (0.12f + 0.88f * sv * sv);
        for (int x = 0; x < kGrid; ++x) {
            const float su = (static_cast<float>(x) / static_cast<float>(kGrid - 1)) * 2.0f - 1.0f;
            const float wx = su * (0.12f + 0.88f * su * su);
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

    GLint prev_vao = 0;
    GLint prev_array_buf = 0;
    GLint prev_elem_buf = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_array_buf);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prev_elem_buf);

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
    LL_INFOS("InRealm") << "Compiled custom per-pixel InRealm ocean GLSL shader successfully." << LL_ENDL;
    return true;
}

void renderOpaqueSeabed(const WaterLayerSpec& water, float ocean_half_x, float ocean_half_y, float base_z) {
    if (!gUIProgram.mProgramObject) {
        return;
    }

    // Raised, sunlit sandy seabed clearly visible when water opacity is lowered!
    const float cx = water.anchor_position[0];
    const float cy = water.anchor_position[1];
    const float r_inner = std::max(water.size_meters[0], water.size_meters[1]) * 0.95f;
    const float bed_z_deep = base_z - 5.5f;
    const float bed_z_shelf = base_z - 2.6f;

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

void InRealmWaterRenderer::renderWaterLayers(double elapsed_seconds, const std::array<float, 3>& camera_pos) {
    if (layers_.empty()) {
        return;
    }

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

    // First draw opaque seabed planes so shallow water shows depth and deep water never exposes void
    for (const auto& water : layers_) {
        const float ocean_half_x = std::max(water.size_meters[0] * 0.5f, 512.0f);
        const float ocean_half_y = std::max(water.size_meters[1] * 0.5f, 512.0f);
        const float base_z = water.anchor_position[2] + water.local_water_level_offset;
        renderOpaqueSeabed(water, ocean_half_x, ocean_half_y, base_z);
    }

    if (!ensureOceanProgram()) {
        return;
    }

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
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_array_buf);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prev_elem_buf);

    const LiveOceanTuning& tune = liveOceanTuning();
    glUseProgram(st.program);
    glBindVertexArray(st.vao);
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
    glUniform1f(st.u_shore_width, tune.shore_width);
    glUniform1f(st.u_opacity, tune.opacity);
    glUniform1f(st.u_reflectivity, tune.reflectivity);
    glUniform3f(st.u_deep_color, tune.deep_rgb[0], tune.deep_rgb[1], tune.deep_rgb[2]);
    glUniform3f(st.u_shallow_color, tune.shallow_rgb[0], tune.shallow_rgb[1], tune.shallow_rgb[2]);
    glUniform3f(st.u_zenith_color, tune.zenith_rgb[0], tune.zenith_rgb[1], tune.zenith_rgb[2]);
    glUniform3f(st.u_horizon_color, tune.horizon_rgb[0], tune.horizon_rgb[1], tune.horizon_rgb[2]);
    glUniformMatrix4fv(st.u_projection, 1, GL_FALSE, gGLProjection);

    for (const auto& water : layers_) {
        const float ocean_half = std::max({water.size_meters[0] * 0.5f, water.size_meters[1] * 0.5f, 512.0f});
        const float island_radius = std::max(water.size_meters[0], water.size_meters[1]) * 0.48f;
        const float base_z = water.anchor_position[2] + water.local_water_level_offset;

        glUniformMatrix4fv(st.u_modelview, 1, GL_FALSE, gGLModelView);
        glUniform2f(st.u_anchor_xy, water.anchor_position[0], water.anchor_position[1]);
        glUniform1f(st.u_base_z, base_z);
        glUniform1f(st.u_wave_amp, tune.wave_height);
        glUniform1f(st.u_wave_freq, std::max(water.wave_frequency, 0.7f));
        glUniform2f(st.u_flow_dir, water.flow_direction[0], water.flow_direction[1]);
        glUniform1f(st.u_ocean_half, ocean_half);
        glUniform1f(st.u_island_radius, island_radius);

        glDrawElements(GL_TRIANGLES, st.index_count, GL_UNSIGNED_INT, nullptr);
    }

    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prev_array_buf));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(prev_elem_buf));
    glUseProgram(static_cast<GLuint>(prev_prog));
    gGL.setSceneBlendType(LLRender::BT_ALPHA);
}

} // namespace hybridworld::inrealm
