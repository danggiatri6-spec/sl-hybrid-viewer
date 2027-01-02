#include "llviewerprecompiledheaders.h"
#include "inrealm_scene_builder.h"
#include "inrealm_water_renderer.h"

#include "llcorehttputil.h"
#include "llcoros.h"
#include "llenvironment.h"
#include "llgl.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llviewertexture.h"

#define TINYGLTF_IMPLEMENTATION
#define TINYGLTF_NO_STB_IMAGE_WRITE
#include "tiny_gltf.h"

#include <boost/json.hpp>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace hybridworld::inrealm {

void setAutoWaterFlowmap(unsigned int tex_id);

namespace {

struct GlbVertex {
    float pos[3];
    float nor[3];
    float uv[2];
    float col[3]; // Vertex AO / color from glTF COLOR_0 (default 1,1,1)
};

struct GlbInstanceData {
    float model[16];
    float tint[3];
};

// Foliage species classification for non-PBR baked seasonal color & winter snow/shedding
// 0 = regular prop/trunk/rock, 1 = evergreen spruce/pine, 2 = larch, 3 = broadleaf
struct GlbPrimitiveGpu {
    GLuint vao = 0;
    GLuint vbo = 0;
    GLuint ebo = 0;
    GLsizei index_count = 0;
    GLuint tex_id = 0;
    GLuint orig_tex_id = 0;
    std::string material_name;
    float base_color[4] = {0.8f, 0.8f, 0.8f, 1.0f};
    float alpha_cutoff = 0.0f; // >0 enables alpha-cutout (MASK)
    bool double_sided = false;
    int foliage_kind = 0;
};

struct GlbModelGpu {
    std::vector<GlbPrimitiveGpu> primitives;
    float bbox_min[3] = {-0.5f, -0.5f, 0.0f};
    float bbox_max[3] = {0.5f, 0.5f, 1.0f};
    bool has_foliage = false;
    bool is_plant = false;
};

struct GlbRenderState {
    GLuint program = 0;
    GLuint inst_vbo = 0;
    size_t inst_vbo_cap = 0;
    bool attempted = false;
    GLint u_vp = -1;
    GLint u_time = -1;
    GLint u_wind_strength = -1;
    GLint u_is_plant = -1;
    GLint u_is_foliage_vs = -1;
    GLint u_base_color = -1;
    GLint u_has_tex = -1;
    GLint u_tex = -1;
    GLint u_sun_dir = -1;
    GLint u_alpha_cutoff = -1;
    GLint u_foliage_kind = -1;
    GLint u_season_mode = -1;
    GLint u_season_strength = -1;
    GLint u_season_dark = -1;
    GLint u_season_light = -1;
    GLint u_snow_dust = -1;
    GLint u_water_z = -1;
    GLint u_clip_water_z = -1;
    GLint u_cam_pos = -1;
    GLint u_rain_wetness = -1;
    GLint u_haze_density = -1;
    GLint u_haze_color = -1;
    GLint u_planar_refl = -1;
    GLint u_has_planar_refl = -1;
    GLint u_viewport_size = -1;
    GLint u_time_fs = -1;
    GLint u_light_count = -1;
    GLint u_light_pos_rad = -1;
    GLint u_light_col_fall = -1;
    static constexpr int kMaxPointLights = 16;
    int point_light_count = 0;
    float point_light_pos_rad[kMaxPointLights * 4] = {};
    float point_light_col_fall[kMaxPointLights * 4] = {};
    GLuint refl_fbo = 0;
    GLuint refl_color_tex = 0;
    GLuint refl_depth_rbo = 0;
    int refl_w = 0;
    int refl_h = 0;
    float rain_wetness = 0.0f;
    float weather_snow = 0.0f;
    float haze_density = 0.0f;
    float haze_color[3] = {0.42f, 0.62f, 0.78f};
    GLuint ext_planar_refl_tex = 0;
    int ext_planar_vp_w = 0;
    int ext_planar_vp_h = 0;
    int season_mode = 0; // 0=Spring, 1=Summer, 2=Autumn, 3=Winter
    float season_strength = 1.00f; // 0.0=original .. 1.0=full seasonal effect
    int season_color_seed = 0; // 0=default seasonal palette, >0=randomized per-tree color seed
    float wind_strength = 0.60f; // 0.0=still .. 3.0=storm
    float foliage_scale = 1.00f; // 0.30 .. 2.50
    float water_level_z = -1e5f; // Active water world Z for wet shoreline darkening & specular
    float sun_dir[3] = {0.45f, 0.35f, 0.82f};
    std::mutex pending_mtx;
    std::unordered_map<std::string, tinygltf::Model> pending_models;
    struct PendingTexOverride {
        std::string model_key;
        int material_index = -1; // -1 = all materials
        bool reset = false;
        int width = 0;
        int height = 0;
        std::vector<uint8_t> rgba;
    };
    std::vector<PendingTexOverride> pending_tex_overrides;
    bool prune_unused_gpu = false;
    uint64_t cloud_load_epoch = 1;
    std::unordered_map<std::string, GlbModelGpu> gpu_models;
};

GlbRenderState& glbState() {
    static GlbRenderState st;
    return st;
}

const char* kGlbVS = R"GLSL(
#version 330 core
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_nor;
layout(location = 2) in vec2 a_uv;
layout(location = 3) in vec3 a_col;
layout(location = 4) in vec4 a_inst_m0;
layout(location = 5) in vec4 a_inst_m1;
layout(location = 6) in vec4 a_inst_m2;
layout(location = 7) in vec4 a_inst_m3;
layout(location = 8) in vec3 a_inst_tint;

uniform mat4 u_vp;
uniform float u_time;
uniform float u_wind_strength;
uniform int u_is_plant;
uniform int u_is_foliage_vs;

out vec3 v_nor;
out vec2 v_uv;
out vec3 v_world_pos;
out vec3 v_col;
out vec3 v_inst_tint;

void main() {
    mat4 model = mat4(a_inst_m0, a_inst_m1, a_inst_m2, a_inst_m3);
    vec4 world_p = model * vec4(a_pos, 1.0);
    if (u_is_plant != 0 && u_wind_strength > 0.001) {
        // Height-weighted cantilever wind sway (roots at z<=0 stay pinned to ground)
        float h = max(a_pos.z, 0.0);
        float phase = dot(model[3].xy, vec2(0.17, 0.23));
        float sway_x = sin(u_time * 1.65 + phase + h * 0.35) + 0.35 * sin(u_time * 3.4 + phase * 1.7 + a_pos.x * 1.9);
        float sway_y = cos(u_time * 1.35 + phase * 1.3 + h * 0.28) + 0.30 * cos(u_time * 2.9 + phase * 2.1 + a_pos.y * 1.9);
        float bend = clamp(h * 0.14, 0.0, 1.8) * (0.35 + 0.65 * clamp(h * 0.12, 0.0, 1.0));
        float leaf_flutter = (u_is_foliage_vs != 0)
            ? (0.06 * sin(u_time * 5.2 + a_pos.x * 4.0 + a_pos.y * 4.0 + phase))
            : 0.0;
        world_p.x += (sway_x * bend + leaf_flutter) * u_wind_strength * 0.22;
        world_p.y += (sway_y * bend + leaf_flutter * 0.7) * u_wind_strength * 0.18;
    }
    v_nor = normalize(mat3(model) * a_nor);
    v_uv = a_uv;
    v_world_pos = world_p.xyz;
    v_col = a_col;
    v_inst_tint = a_inst_tint;
    gl_Position = u_vp * world_p;
}
)GLSL";

const char* kGlbFS = R"GLSL(
#version 330 core
in vec3 v_nor;
in vec2 v_uv;
in vec3 v_world_pos;
in vec3 v_col;
in vec3 v_inst_tint;

uniform vec4 u_base_color;
uniform int u_has_tex;
uniform sampler2D u_tex;
uniform vec3 u_sun_dir;
uniform float u_alpha_cutoff;
uniform int u_foliage_kind;
uniform int u_season_mode;
uniform float u_season_strength;
uniform vec3 u_season_dark;
uniform vec3 u_season_light;
uniform float u_snow_dust;
uniform float u_water_z;
uniform float u_clip_water_z;
uniform vec3 u_cam_pos;
uniform float u_rain_wetness;
uniform float u_haze_density;
uniform vec3 u_haze_color;
uniform sampler2D u_planar_refl;
uniform int u_has_planar_refl;
uniform vec2 u_viewport_size;
uniform float u_time_fs;
uniform int u_light_count;
uniform vec4 u_light_pos_rad[16];  // xyz = world/agent pos, w = radius
uniform vec4 u_light_col_fall[16]; // rgb = linear color*intensity, w = falloff

out vec4 FragColor;

float hash21(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

float vnoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash21(i);
    float b = hash21(i + vec2(1.0, 0.0));
    float c = hash21(i + vec2(0.0, 1.0));
    float d = hash21(i + vec2(1.0, 1.0));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

void main() {
    if (v_world_pos.z < u_clip_water_z) {
        discard;
    }
    vec4 col = u_base_color;
    vec3 srgb_rgb = u_base_color.rgb;
    if (u_has_tex != 0) {
        vec4 tex = texture(u_tex, v_uv);
        srgb_rgb *= tex.rgb;
        // Decode sRGB baseColorTexture to Linear space so SL's HDR/sRGB output pass does not double-gamma wash out colors
        tex.rgb = pow(max(tex.rgb, vec3(0.0)), vec3(2.2));
        col *= tex;
    }
    // Alpha cutout with mip-preserving fwidth threshold so distant foliage cards never thin out / drop leaves
    if (u_alpha_cutoff > 0.0) {
        float mipFactor = clamp(length(fwidth(v_uv)) * 18.0, 0.0, 1.0);
        if (col.a < u_alpha_cutoff * mix(1.0, 0.22, mipFactor)) {
            discard;
        }
    } else if (col.a < 0.35) {
        discard;
    }

    // Flip normal for double-sided foliage cards so backfaces are never pitch black
    vec3 face_nor = gl_FrontFacing ? normalize(v_nor) : -normalize(v_nor);
    vec3 base_albedo = col.rgb * v_col * v_inst_tint;
    vec3 albedo = base_albedo;
    vec3 n = face_nor;
    float detail = 0.0;
    float s_str = clamp(u_season_strength, 0.0, 1.0);

    if (u_foliage_kind >= 1 && u_foliage_kind <= 3) {
        // Non-PBR baked foliage seasonal hue/coverage shift (preserves texture luminance; s_str controls intensity)
        float leafLum = clamp(dot(srgb_rgb, vec3(0.28, 0.62, 0.10)) * 2.4, 0.0, 1.0);
        vec3 season_dark_lin = pow(max(u_season_dark, vec3(0.0)), vec3(2.2));
        vec3 season_light_lin = pow(max(u_season_light, vec3(0.0)), vec3(2.2));
        vec3 seasonCol = mix(season_dark_lin, season_light_lin, smoothstep(0.05, 0.92, leafLum));

        if (u_season_mode == 2) {
            // Rich per-tree autumn diversity even within the same species:
            // use v_inst_tint's R/G/B balance as a per-tree selector across 4 distinct autumn palettes
            // (deep olive-green, sunlit golden-yellow, warm amber-orange, maple crimson-red)
            float treeSel = clamp((v_inst_tint.r - v_inst_tint.b) * 0.9 + (v_inst_tint.g - 0.85) * 0.6, 0.0, 1.0);
            float crownGrad = clamp(fract(v_world_pos.z * 0.12) * 0.35 + leafLum * 0.65, 0.0, 1.0);
            vec3 palOlive  = mix(vec3(0.04, 0.11, 0.03), vec3(0.22, 0.32, 0.06), crownGrad);
            vec3 palGold   = mix(vec3(0.24, 0.14, 0.01), vec3(0.88, 0.60, 0.05), crownGrad);
            vec3 palAmber  = mix(vec3(0.26, 0.07, 0.01), vec3(0.86, 0.30, 0.03), crownGrad);
            vec3 palCrimson = mix(vec3(0.18, 0.02, 0.01), vec3(0.68, 0.09, 0.04), crownGrad);
            vec3 richAutumn = (treeSel < 0.33)
                ? mix(palOlive, palGold, treeSel / 0.33)
                : ((treeSel < 0.66)
                    ? mix(palGold, palAmber, (treeSel - 0.33) / 0.33)
                    : mix(palAmber, palCrimson, (treeSel - 0.66) / 0.34));
            seasonCol = mix(seasonCol, richAutumn, 0.78);
        } else {
            // Preserve per-instance randomized hue tint (v_inst_tint) in other seasons
            float tintLum = max(dot(v_inst_tint, vec3(0.2126, 0.7152, 0.0722)), 0.05);
            vec3 tintChroma = v_inst_tint / tintLum;
            seasonCol *= pow(clamp(tintChroma, vec3(0.25), vec3(2.4)), vec3(1.2));
        }

        // Luminance-matched chroma shift so s_str changes hue/saturation instead of brightness
        float baseLum = max(dot(base_albedo, vec3(0.2126, 0.7152, 0.0722)), 0.015);
        float targetLum = max(dot(seasonCol, vec3(0.2126, 0.7152, 0.0722)), 0.015);
        vec3 chromaMatched = seasonCol * (baseLum / targetLum);
        if (u_season_mode == 1) {
            chromaMatched = mix(chromaMatched, chromaMatched * vec3(0.76, 1.08, 0.78), 0.55);
        }
        albedo = mix(base_albedo, chromaMatched, s_str);
        if (u_snow_dust > 0.01) {
            float sd = clamp(u_snow_dust, 0.0, 1.0);
            float snowThreshLo = mix(0.92, 0.05, sd);
            float snowThreshHi = mix(1.00, 0.62, sd);
            float topSnow = smoothstep(snowThreshLo, snowThreshHi, abs(n.z) * 0.55 + leafLum * 0.55) * sd;
            vec3 snow_lin = vec3(0.21, 0.24, 0.28);
            albedo = mix(albedo, snow_lin, clamp(topSnow, 0.0, 0.86));
        }
    } else {
        // High-frequency world-space micro-detail so large terrains stay crisp up close (skipped on tree foliage)
        float d1 = vnoise(v_world_pos.xy * 1.35) - 0.5;
        float d2 = vnoise(v_world_pos.xy * 5.80) - 0.5;
        detail = d1 * 0.10 + d2 * 0.06;
        n = normalize(face_nor + vec3(d1 * 0.08, d2 * 0.08, 0.0));

        if (u_foliage_kind == 4) {
            // Detect genuinely green hillside grass in sRGB space + gentle slope so grey/brown rocks & steep cliffs NEVER shift in Spring/Summer/Autumn
            float c_max = max(srgb_rgb.r, max(srgb_rgb.g, srgb_rgb.b));
            float c_min = min(srgb_rgb.r, min(srgb_rgb.g, srgb_rgb.b));
            float chroma = smoothstep(0.05, 0.14, c_max - c_min);
            float g_vs_b = smoothstep(0.05, 0.18, srgb_rgb.g - srgb_rgb.b * 1.15);
            float g_vs_r = smoothstep(0.01, 0.12, srgb_rgb.g - srgb_rgb.r * 1.03);
            float slope_grass = smoothstep(0.58, 0.80, face_nor.z);
            float grassMask = clamp(g_vs_b * g_vs_r * chroma * slope_grass, 0.0, 1.0);
            float patchNoise = vnoise(v_world_pos.xy * 0.065) * 0.65 + vnoise(v_world_pos.xy * 0.22) * 0.35;
            float baseLum = max(dot(albedo, vec3(0.2126, 0.7152, 0.0722)), 0.015);
            if (u_season_mode == 0) {
                vec3 springTint = albedo * vec3(0.94, 1.14, 0.84);
                float tLum = max(dot(springTint, vec3(0.2126, 0.7152, 0.0722)), 0.015);
                albedo = mix(albedo, springTint * (baseLum / tLum), grassMask * s_str * 0.60);
            } else if (u_season_mode == 1) {
                vec3 deepGreen = albedo * vec3(0.68, 1.12, 0.70);
                float tLum = max(dot(deepGreen, vec3(0.2126, 0.7152, 0.0722)), 0.015);
                albedo = mix(albedo, deepGreen * (baseLum / tLum), grassMask * s_str * 0.85);
            } else if (u_season_mode == 2) {
                // Autumn hillside grass: organic patches of golden-ochre, warm russet, and fading olive
                vec3 goldGrass   = vec3(albedo.g * 1.38, albedo.g * 0.86, albedo.b * 0.32);
                vec3 russetGrass = vec3(albedo.g * 1.30, albedo.g * 0.56, albedo.b * 0.24);
                vec3 autumnGrass = mix(goldGrass, russetGrass, smoothstep(0.35, 0.78, patchNoise));
                float tLum = max(dot(autumnGrass, vec3(0.2126, 0.7152, 0.0722)), 0.015);
                albedo = mix(albedo, autumnGrass * (baseLum / tLum), grassMask * s_str * mix(0.70, 0.96, patchNoise));
            } else if (u_season_mode == 3 && s_str > 0.005) {
                // Winter != automatic snow: dormant muted olive-tan grass instead of white snow!
                vec3 dormant = mix(albedo, vec3(dot(albedo, vec3(0.30, 0.55, 0.15))) * vec3(0.76, 0.70, 0.54), grassMask * s_str * 0.78);
                albedo = dormant;
            }
            if (u_snow_dust > 0.01) {
                float sd = clamp(u_snow_dust, 0.0, 1.0);
                vec3 snowCol = vec3(0.19, 0.22, 0.26);
                float upSlope = smoothstep(mix(0.92, 0.36, sd), mix(0.99, 0.82, sd), n.z);
                float snowMask = clamp(upSlope * mix(0.65, 0.92, grassMask) * sd, 0.0, 0.90);
                albedo = mix(albedo, snowCol, snowMask);
            }
        } else if (u_foliage_kind == 5) {
            // Rocks & boulders stay natural rock unless weather is actively Snow!
            if (u_snow_dust > 0.01) {
                float sd = clamp(u_snow_dust, 0.0, 1.0);
                float topSnow = smoothstep(mix(0.95, 0.48, sd), mix(1.00, 0.84, sd), n.z) * sd;
                vec3 snowCol = vec3(0.19, 0.22, 0.26);
                albedo = mix(albedo, snowCol, clamp(topSnow * 0.85, 0.0, 0.85));
            }
        }
    }

    float raw_ndl = dot(n, normalize(u_sun_dir));
)GLSL"
R"GLSL(
    float ndl = (u_foliage_kind >= 1 && u_foliage_kind <= 3) ? clamp(raw_ndl * 0.5 + 0.5, 0.0, 1.0) : max(raw_ndl, 0.0);
    // Wet shoreline band + Rain wetness & reflective ground puddles
    float wet_spec = 0.0;
    vec3 puddle_refl = vec3(0.0);
    float puddle_blend = 0.0;
    if (!(u_foliage_kind >= 1 && u_foliage_kind <= 3)) {
        vec3 view_dir = normalize(u_cam_pos - v_world_pos);
        if (u_water_z > -1e4) {
            float h_above = v_world_pos.z - u_water_z;
            if (h_above > -1.8 && h_above < 0.45) {
                float wet = (1.0 - smoothstep(0.02, 0.42, h_above)) * smoothstep(-1.8, -0.05, h_above);
                albedo *= mix(1.0, 0.56, wet);
                vec3 half_v = normalize(normalize(u_sun_dir) + view_dir);
                wet_spec = pow(max(dot(n, half_v), 0.0), 48.0) * wet * 0.32 * max(raw_ndl, 0.0);
            }
        }
        if (u_rain_wetness > 0.01 && n.z > 0.65) {
            float up_mask = smoothstep(0.65, 0.88, n.z);
            float rw = clamp(u_rain_wetness, 0.0, 1.0) * up_mask;
            // Wet darkened surface + tight glossy highlight (never frosty white on rock tops)
            albedo *= mix(1.0, 0.62, rw * 0.85);
            vec3 half_v = normalize(normalize(u_sun_dir) + view_dir);
            wet_spec += pow(max(dot(n, half_v), 0.0), 160.0) * rw * 0.20;

            // Natural rain puddles on flatter ground (n.z > 0.84), visible across normal gameplay range
            float dist_p = length(v_world_pos - u_cam_pos);
            float puddle_dist_fade = 1.0 - smoothstep(55.0, 110.0, dist_p);
            float pn = vnoise(v_world_pos.xy * 0.19) * 0.62 + vnoise(v_world_pos.xy * 0.48) * 0.38;
            float puddle = smoothstep(0.42, 0.66, pn) * smoothstep(0.84, 0.95, n.z) * rw * puddle_dist_fade;
            if (puddle > 0.02) {
                // Organic, randomly-jittered, clearly visible raindrop ripples
                vec2 rgrid = v_world_pos.xy * 0.62;
                vec2 rcell = floor(rgrid);
                float cseed = hash21(rcell * 1.37 + vec2(4.1, 9.2));
                float t_shift = u_time_fs * (0.62 + cseed * 0.68) + cseed * 23.0;
                float t_cycle = floor(t_shift);
                float r_active = step(0.78, hash21(rcell + vec2(t_cycle * 17.3, t_cycle * 11.7)));
                vec2 rjitter = vec2(hash21(rcell + vec2(t_cycle * 2.1, 1.3)), hash21(rcell + vec2(3.7, t_cycle * 1.9))) - 0.5;
                vec2 rlocal = fract(rgrid) - 0.5 - rjitter * 0.72;
                float rphase = fract(t_shift);
                float r_max = 0.18 + hash21(rcell + vec2(t_cycle, 5.9)) * 0.24;
                float rdist = length(rlocal);
                float ring = sin((rdist - rphase * r_max) * 34.0) * exp(-abs(rdist - rphase * r_max) * 14.0) * (1.0 - rphase);
                float ripple = ring * r_active * smoothstep(r_max + 0.08, 0.03, rdist) * puddle * 1.15;
                vec2 rn_xy = normalize(rlocal + vec2(1e-4)) * ripple * 0.022;
                // Subtle sky tint when looking straight down (pr.a == 0) so close-up puddles still read as glossy wet water without looking snowy
                float fres = clamp(0.36 + 0.52 * pow(1.0 - max(dot(vec3(0.0, 0.0, 1.0), view_dir), 0.01), 1.6), 0.36, 0.88);
                vec3 sky_puddle = mix(vec3(0.024, 0.036, 0.056), vec3(0.062, 0.090, 0.132), clamp(1.0 - abs(view_dir.z), 0.0, 1.0));
                float refl_hit = 0.0;
                if (u_has_planar_refl > 0 && u_viewport_size.x > 1.0 && u_viewport_size.y > 1.0) {
                    vec2 suv = clamp(gl_FragCoord.xy / u_viewport_size + rn_xy * 0.45, vec2(0.002), vec2(0.998));
                    vec4 pr = texture(u_planar_refl, suv);
                    refl_hit = clamp(pr.a, 0.0, 1.0);
                    sky_puddle = mix(sky_puddle, pr.rgb * 1.18, refl_hit * 0.98);
                }
                puddle_refl = sky_puddle + vec3(0.30, 0.36, 0.44) * abs(ripple);
                puddle_blend = clamp(puddle * mix(fres * 0.62, max(fres, 0.82), refl_hit), 0.0, 0.90);
            }
        }
        // Vertical & steep surfaces (rocks, cliffs, walls, GLB glass): NO mirror reflection, only downward raindrop streaks!
        if (u_rain_wetness > 0.02 && abs(n.z) < 0.62) {
            float vert_mask = (1.0 - smoothstep(0.32, 0.62, abs(n.z))) * clamp(u_rain_wetness, 0.0, 1.0);
            float horiz = (abs(n.x) > abs(n.y)) ? v_world_pos.y : v_world_pos.x;
            // Layer 1 + Layer 2 staggered vertical water-streak columns
            float streak_acc = 0.0;
            float bead_acc = 0.0;
            for (int layer = 0; layer < 2; ++layer) {
                float scale_x = (layer == 0) ? 7.5 : 13.0;
                float scale_y = (layer == 0) ? 0.55 : 0.85;
                float col_id = floor(horiz * scale_x + float(layer) * 31.7);
                float col_r = hash21(vec2(col_id, float(layer) * 17.3 + 5.1));
                float wobble = sin(v_world_pos.z * 4.5 + col_r * 19.0) * 0.10;
                float fx = fract(horiz * scale_x) - 0.5 + (col_r - 0.5) * 0.35 + wobble;
                float spd = (0.045 + 0.070 * col_r) * (layer == 0 ? 1.0 : 0.65);
                // Droplet head at bottom (sy~0.08), trail above it, creeping slowly downward (-Z)
                float sy = fract(v_world_pos.z * scale_y + u_time_fs * spd + sin(u_time_fs * 0.7 + col_r * 11.0) * 0.025 + col_r * 13.7);
                float trail_w = mix(0.055, 0.018, sy);
                float trail = (1.0 - smoothstep(0.0, trail_w, abs(fx))) * smoothstep(0.02, 0.10, sy) * (1.0 - smoothstep(0.18, 0.78, sy));
                float bead_d = length(vec2(fx * 2.2, (sy - 0.08) * 5.2));
                float bead = 1.0 - smoothstep(0.06, 0.18, bead_d);
                float active_col = step(0.32, hash21(vec2(col_id, floor(u_time_fs * 0.04 + col_r * 7.0))));
                streak_acc += trail * active_col * (layer == 0 ? 0.85 : 0.55);
                bead_acc += bead * active_col;
            }
            float wet_trace = clamp(streak_acc + bead_acc, 0.0, 1.0) * vert_mask;
            albedo *= mix(1.0, 0.78, vert_mask * 0.45 + wet_trace * 0.35);
            vec3 half_v = normalize(normalize(u_sun_dir) + view_dir);
            wet_spec += (pow(max(dot(n, half_v), 0.0), 42.0) * 0.55 + 0.18) * (streak_acc * 0.45 + bead_acc * 0.95) * vert_mask;
        }
    }
    // Day/Night transition driven by sun elevation (true dark moonlit night when sun_dir.z < 0)
    float day_factor = smoothstep(-0.14, 0.18, u_sun_dir.z);
    float hemi = 0.5 + 0.5 * clamp(n.z, -1.0, 1.0);
    vec3 day_amb = mix(vec3(0.24, 0.23, 0.21), vec3(0.35, 0.39, 0.45), hemi);
    vec3 night_amb = mix(vec3(0.022, 0.028, 0.052), vec3(0.042, 0.058, 0.098), hemi);
    vec3 ambient = mix(night_amb, day_amb, day_factor);
    vec3 moon_dir = normalize(vec3(-0.35, 0.45, 0.65));
    float moon_ndl = (u_foliage_kind >= 1 && u_foliage_kind <= 3)
        ? clamp(dot(n, moon_dir) * 0.5 + 0.5, 0.0, 1.0)
        : max(dot(n, moon_dir), 0.0);
    vec3 sun_lit = vec3(0.96, 0.92, 0.85) * ndl * day_factor
                 + vec3(0.095, 0.125, 0.200) * moon_ndl * (1.0 - day_factor);

    // Accumulate up to 16 local SL Point Lights (house lamps, porch lights, glowing prims)
    vec3 pt_diffuse = vec3(0.0);
    vec3 pt_spec = vec3(0.0);
    vec3 view_dir_lit = normalize(u_cam_pos - v_world_pos);
    float wet_spec_scale = (u_rain_wetness > 0.01 && n.z > 0.65) ? clamp(u_rain_wetness, 0.0, 1.0) : 0.0;
    for (int li = 0; li < u_light_count && li < 16; ++li) {
        vec3 to_l = u_light_pos_rad[li].xyz - v_world_pos;
        float rad = max(u_light_pos_rad[li].w, 0.1);
        float dist = length(to_l);
        if (dist < rad) {
            vec3 ldir = to_l / max(dist, 1e-4);
            float att = clamp(1.0 - dist / rad, 0.0, 1.0);
            att = pow(att, clamp(u_light_col_fall[li].w, 0.5, 3.0));
            float l_ndl = (u_foliage_kind >= 1 && u_foliage_kind <= 3)
                ? clamp(dot(n, ldir) * 0.5 + 0.5, 0.0, 1.0)
                : max(dot(n, ldir), 0.0);
            vec3 lcol = u_light_col_fall[li].rgb;
            pt_diffuse += lcol * l_ndl * att * 1.45;
            if (wet_spec_scale > 0.01) {
                vec3 hv = normalize(ldir + view_dir_lit);
                pt_spec += lcol * pow(max(dot(n, hv), 0.0), 48.0) * att * wet_spec_scale * 0.65;
            }
        }
    }

    // Suppress wet/puddle specular glare only when snow is actually accumulating
    float snow_dampen = 1.0 - clamp(u_snow_dust, 0.0, 1.0);
    wet_spec *= snow_dampen;
    puddle_blend *= snow_dampen;

    // +10% brightness boost for Morning & Noon (leaves Evening sunset & dark Night untouched)
    float day_boost = 1.0 + 0.10 * smoothstep(0.14, 0.26, u_sun_dir.z);
    vec3 lit = albedo * (ambient + sun_lit + pt_diffuse) * (1.0 + detail) * day_boost
             + vec3(1.0, 0.97, 0.92) * wet_spec * max(day_factor, 0.25)
             + pt_spec;
    puddle_refl = mix(puddle_refl * mix(0.22, 1.0, day_factor), puddle_refl, 0.35) + pt_spec * 1.25;
    lit = mix(lit, puddle_refl, puddle_blend);
    if (u_haze_density > 0.001) {
        // Keep near-field (within 30m) completely crisp; stronger atmospheric veil at high slider values (never white silhouettes)
        float dist_h = max(length(v_world_pos - u_cam_pos) - 30.0, 0.0);
        float haze_k = u_haze_density * 0.0085;
        float fog = (1.0 - exp(-(dist_h * haze_k) * (dist_h * haze_k))) * 0.78;
        vec3 haze_lin = pow(clamp(u_haze_color, 0.0, 1.0), vec3(2.2)) * 0.68;
        lit = mix(lit, haze_lin, clamp(fog, 0.0, 0.78));
    }
    lit = lit / (vec3(1.0) + 0.12 * lit);
    FragColor = vec4(lit, 1.0);
}
)GLSL";

GLuint compileStage(GLenum type, const char* src) {
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, nullptr);
    glCompileShader(sh);
    GLint ok = GL_FALSE;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

bool ensureGlbShader() {
    auto& st = glbState();
    if (st.program) return true;
    if (st.attempted) return false;
    st.attempted = true;

    GLuint vs = compileStage(GL_VERTEX_SHADER, kGlbVS);
    GLuint fs = compileStage(GL_FRAGMENT_SHADER, kGlbFS);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return false;
    }
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint ok = GL_FALSE;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        glDeleteProgram(prog);
        return false;
    }
    st.program = prog;
    st.u_vp = glGetUniformLocation(prog, "u_vp");
    st.u_time = glGetUniformLocation(prog, "u_time");
    st.u_wind_strength = glGetUniformLocation(prog, "u_wind_strength");
    st.u_is_plant = glGetUniformLocation(prog, "u_is_plant");
    st.u_is_foliage_vs = glGetUniformLocation(prog, "u_is_foliage_vs");
    st.u_base_color = glGetUniformLocation(prog, "u_base_color");
    st.u_has_tex = glGetUniformLocation(prog, "u_has_tex");
    st.u_tex = glGetUniformLocation(prog, "u_tex");
    st.u_sun_dir = glGetUniformLocation(prog, "u_sun_dir");
    st.u_alpha_cutoff = glGetUniformLocation(prog, "u_alpha_cutoff");
    st.u_foliage_kind = glGetUniformLocation(prog, "u_foliage_kind");
    st.u_season_mode = glGetUniformLocation(prog, "u_season_mode");
    st.u_season_strength = glGetUniformLocation(prog, "u_season_strength");
    st.u_season_dark = glGetUniformLocation(prog, "u_season_dark");
    st.u_season_light = glGetUniformLocation(prog, "u_season_light");
    st.u_snow_dust = glGetUniformLocation(prog, "u_snow_dust");
    st.u_water_z = glGetUniformLocation(prog, "u_water_z");
    st.u_clip_water_z = glGetUniformLocation(prog, "u_clip_water_z");
    st.u_cam_pos = glGetUniformLocation(prog, "u_cam_pos");
    st.u_rain_wetness = glGetUniformLocation(prog, "u_rain_wetness");
    st.u_haze_density = glGetUniformLocation(prog, "u_haze_density");
    st.u_haze_color = glGetUniformLocation(prog, "u_haze_color");
    st.u_planar_refl = glGetUniformLocation(prog, "u_planar_refl");
    st.u_has_planar_refl = glGetUniformLocation(prog, "u_has_planar_refl");
    st.u_viewport_size = glGetUniformLocation(prog, "u_viewport_size");
    st.u_time_fs = glGetUniformLocation(prog, "u_time_fs");
    st.u_light_count = glGetUniformLocation(prog, "u_light_count");
    st.u_light_pos_rad = glGetUniformLocation(prog, "u_light_pos_rad");
    st.u_light_col_fall = glGetUniformLocation(prog, "u_light_col_fall");
    if (!st.inst_vbo) {
        glGenBuffers(1, &st.inst_vbo);
    }
    return true;
}

void mat4Mul(const float a[16], const float b[16], float out[16]) {
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            out[col * 4 + row] =
                a[0 * 4 + row] * b[col * 4 + 0] +
                a[1 * 4 + row] * b[col * 4 + 1] +
                a[2 * 4 + row] * b[col * 4 + 2] +
                a[3 * 4 + row] * b[col * 4 + 3];
        }
    }
}

void buildTransformMatrix(
    const std::array<float, 3>& pos,
    const std::array<float, 3>& rot_deg,
    const std::array<float, 3>& scl,
    float out[16])
{
    const float kDeg2Rad = 3.1415926535f / 180.0f;
    const float cx = std::cos(rot_deg[0] * kDeg2Rad);
    const float sx = std::sin(rot_deg[0] * kDeg2Rad);
    const float cy = std::cos(rot_deg[1] * kDeg2Rad);
    const float sy = std::sin(rot_deg[1] * kDeg2Rad);
    const float cz = std::cos(rot_deg[2] * kDeg2Rad);
    const float sz = std::sin(rot_deg[2] * kDeg2Rad);

    // Full 3-axis R = Rz(z) * Ry(y) * Rx(x) column-major OpenGL matrix
    const float r00 = cz * cy;
    const float r01 = cz * sy * sx - sz * cx;
    const float r02 = cz * sy * cx + sz * sx;
    const float r10 = sz * cy;
    const float r11 = sz * sy * sx + cz * cx;
    const float r12 = sz * sy * cx - cz * sx;
    const float r20 = -sy;
    const float r21 = cy * sx;
    const float r22 = cy * cx;

    std::memset(out, 0, sizeof(float) * 16);
    out[0]  = r00 * scl[0];
    out[1]  = r10 * scl[0];
    out[2]  = r20 * scl[0];
    out[4]  = r01 * scl[1];
    out[5]  = r11 * scl[1];
    out[6]  = r21 * scl[1];
    out[8]  = r02 * scl[2];
    out[9]  = r12 * scl[2];
    out[10] = r22 * scl[2];
    out[12] = pos[0];
    out[13] = pos[1];
    out[14] = pos[2];
    out[15] = 1.0f;
}

void uploadPendingModelToGpu(const std::string& key, const tinygltf::Model& model) {
    auto& st = glbState();
    GlbModelGpu gpu;
    gpu.bbox_min[0] = gpu.bbox_min[1] = gpu.bbox_min[2] = 1e9f;
    gpu.bbox_max[0] = gpu.bbox_max[1] = gpu.bbox_max[2] = -1e9f;

    GLint prev_vao = 0, prev_array_buf = 0, prev_elem_buf = 0, prev_active = 0, prev_tex = 0, prev_unpack = 4;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_array_buf);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prev_elem_buf);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &prev_unpack);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

    // Mark textures referenced by alphaMode=="MASK" materials so they use GL_CLAMP_TO_EDGE
    std::vector<bool> tex_is_mask(model.textures.size(), false);
    for (const auto& m : model.materials) {
        if (m.alphaMode == "MASK") {
            int t_idx = m.pbrMetallicRoughness.baseColorTexture.index;
            if (t_idx >= 0 && t_idx < static_cast<int>(tex_is_mask.size())) {
                tex_is_mask[t_idx] = true;
            }
        }
    }

    std::vector<GLuint> tex_ids(model.textures.size(), 0);
    for (size_t ti = 0; ti < model.textures.size(); ++ti) {
        int img_idx = model.textures[ti].source;
        if (img_idx < 0 || img_idx >= static_cast<int>(model.images.size())) continue;
        const auto& img = model.images[img_idx];
        if (img.image.empty() || img.width <= 0 || img.height <= 0 || img.component <= 0) continue;

        // Downsample oversized GLB textures (> 1024px) to cut VRAM & upload spikes by up to 16x
        constexpr int kMaxGlbTexDim = 1024;
        int upload_w = img.width;
        int upload_h = img.height;
        const uint8_t* upload_ptr = img.image.data();
        std::vector<uint8_t> resized;
        if (img.width > kMaxGlbTexDim || img.height > kMaxGlbTexDim) {
            const float scale = static_cast<float>(kMaxGlbTexDim) / static_cast<float>(std::max(img.width, img.height));
            upload_w = std::max(1, static_cast<int>(std::round(img.width * scale)));
            upload_h = std::max(1, static_cast<int>(std::round(img.height * scale)));
            const int comp = img.component;
            resized.resize(static_cast<size_t>(upload_w) * upload_h * comp);
            for (int dy = 0; dy < upload_h; ++dy) {
                const int sy0 = (dy * img.height) / upload_h;
                const int sy1 = std::min(img.height - 1, std::max(sy0, ((dy + 1) * img.height) / upload_h - 1));
                for (int dx = 0; dx < upload_w; ++dx) {
                    const int sx0 = (dx * img.width) / upload_w;
                    const int sx1 = std::min(img.width - 1, std::max(sx0, ((dx + 1) * img.width) / upload_w - 1));
                    uint32_t acc[4] = {0, 0, 0, 0};
                    uint32_t cnt = 0;
                    for (int sy = sy0; sy <= sy1; ++sy) {
                        const uint8_t* row = img.image.data() + (static_cast<size_t>(sy) * img.width) * comp;
                        for (int sx = sx0; sx <= sx1; ++sx) {
                            const uint8_t* px = row + static_cast<size_t>(sx) * comp;
                            for (int c = 0; c < comp && c < 4; ++c) acc[c] += px[c];
                            ++cnt;
                        }
                    }
                    uint8_t* dst = resized.data() + (static_cast<size_t>(dy) * upload_w + dx) * comp;
                    const uint32_t div = std::max<uint32_t>(1, cnt);
                    for (int c = 0; c < comp && c < 4; ++c) {
                        dst[c] = static_cast<uint8_t>(acc[c] / div);
                    }
                }
            }
            upload_ptr = resized.data();
        }

        GLuint tid = 0;
        glGenTextures(1, &tid);
        glBindTexture(GL_TEXTURE_2D, tid);
        GLenum fmt = (img.component == 4) ? GL_RGBA : (img.component == 3 ? GL_RGB : GL_RED);
        GLint internal_fmt = static_cast<GLint>(fmt);
        // Use GPU hardware texture compression (BC1/BC3/DXT) for >= 64px textures (~4-6x less VRAM)
        if (upload_w >= 64 && upload_h >= 64) {
            if (img.component == 4) internal_fmt = GL_COMPRESSED_RGBA;
            else if (img.component == 3) internal_fmt = GL_COMPRESSED_RGB;
        }
        glTexImage2D(GL_TEXTURE_2D, 0, internal_fmt, upload_w, upload_h, 0, fmt, GL_UNSIGNED_BYTE, upload_ptr);
        glGenerateMipmap(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        GLint wrap = tex_is_mask[ti] ? GL_CLAMP_TO_EDGE : GL_REPEAT;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
#ifdef GL_TEXTURE_MAX_ANISOTROPY_EXT
        if (tex_is_mask[ti]) {
            glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, 8.0f);
        }
#endif
        tex_ids[ti] = tid;
    }

    // Batch primitives by material properties so instanced GLBs (e.g. 500+ trees) render in minimal draw calls
    struct BatchedBucket {
        GLuint tex_id = 0;
        std::string material_name;
        float base_color[4] = {0.8f, 0.8f, 0.8f, 1.0f};
        float alpha_cutoff = 0.0f;
        bool double_sided = false;
        int foliage_kind = 0;
        std::vector<GlbVertex> verts;
        std::vector<uint32_t> indices;
    };
    std::vector<BatchedBucket> buckets;
    auto findOrCreateBucket = [&](GLuint tex_id, const std::string& mat_name, const float bc[4], float alpha_cutoff, bool double_sided, int foliage_kind) -> BatchedBucket& {
        for (auto& b : buckets) {
            if (b.tex_id == tex_id &&
                b.material_name == mat_name &&
                b.double_sided == double_sided &&
                b.foliage_kind == foliage_kind &&
                std::abs(b.alpha_cutoff - alpha_cutoff) < 1e-3f &&
                std::abs(b.base_color[0] - bc[0]) < 1e-3f &&
                std::abs(b.base_color[1] - bc[1]) < 1e-3f &&
                std::abs(b.base_color[2] - bc[2]) < 1e-3f &&
                std::abs(b.base_color[3] - bc[3]) < 1e-3f) {
                return b;
            }
        }
        BatchedBucket nb;
        nb.tex_id = tex_id;
        nb.material_name = mat_name;
        nb.alpha_cutoff = alpha_cutoff;
        nb.double_sided = double_sided;
        nb.foliage_kind = foliage_kind;
        for (int c = 0; c < 4; ++c) nb.base_color[c] = bc[c];
        buckets.push_back(std::move(nb));
        return buckets.back();
    };

    auto processMesh = [&](const tinygltf::Mesh& mesh, const float node_mat[16]) {
        for (const auto& prim : mesh.primitives) {
            if (prim.mode != TINYGLTF_MODE_TRIANGLES && prim.mode != -1) continue;
            auto pos_it = prim.attributes.find("POSITION");
            if (pos_it == prim.attributes.end()) continue;

            const auto& pos_acc = model.accessors[pos_it->second];
            const auto& pos_bv = model.bufferViews[pos_acc.bufferView];
            const auto& pos_buf = model.buffers[pos_bv.buffer];
            const uint8_t* pos_ptr = pos_buf.data.data() + pos_bv.byteOffset + pos_acc.byteOffset;
            size_t pos_stride = pos_acc.ByteStride(pos_bv) ? pos_acc.ByteStride(pos_bv) : 12;

            const uint8_t* nor_ptr = nullptr;
            size_t nor_stride = 12;
            if (auto it = prim.attributes.find("NORMAL"); it != prim.attributes.end()) {
                const auto& acc = model.accessors[it->second];
                const auto& bv = model.bufferViews[acc.bufferView];
                nor_ptr = model.buffers[bv.buffer].data.data() + bv.byteOffset + acc.byteOffset;
                if (acc.ByteStride(bv)) nor_stride = acc.ByteStride(bv);
            }

            const uint8_t* uv_ptr = nullptr;
            size_t uv_stride = 8;
            if (auto it = prim.attributes.find("TEXCOORD_0"); it != prim.attributes.end()) {
                const auto& acc = model.accessors[it->second];
                const auto& bv = model.bufferViews[acc.bufferView];
                if (acc.componentType == TINYGLTF_COMPONENT_TYPE_FLOAT) {
                    uv_ptr = model.buffers[bv.buffer].data.data() + bv.byteOffset + acc.byteOffset;
                    if (acc.ByteStride(bv)) uv_stride = acc.ByteStride(bv);
                }
            }

            const uint8_t* col_ptr = nullptr;
            size_t col_stride = 12;
            int col_comp_type = TINYGLTF_COMPONENT_TYPE_FLOAT;
            if (auto it = prim.attributes.find("COLOR_0"); it != prim.attributes.end()) {
                const auto& acc = model.accessors[it->second];
                const auto& bv = model.bufferViews[acc.bufferView];
                col_ptr = model.buffers[bv.buffer].data.data() + bv.byteOffset + acc.byteOffset;
                col_comp_type = acc.componentType;
                size_t comps = (acc.type == TINYGLTF_TYPE_VEC4) ? 4 : 3;
                size_t comp_sz = (col_comp_type == TINYGLTF_COMPONENT_TYPE_FLOAT) ? 4 :
                                 (col_comp_type == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT ? 2 : 1);
                col_stride = acc.ByteStride(bv) ? acc.ByteStride(bv) : (comps * comp_sz);
            }

            float bc[4] = {0.8f, 0.8f, 0.8f, 1.0f};
            GLuint tex_id = 0;
            std::string mat_name;
            float alpha_cutoff = 0.0f;
            bool double_sided = false;
            int foliage_kind = 0;
            if (prim.material >= 0 && prim.material < static_cast<int>(model.materials.size())) {
                const auto& m = model.materials[prim.material];
                mat_name = m.name.empty() ? ("Material #" + std::to_string(prim.material)) : m.name;
                const auto& bcf = m.pbrMetallicRoughness.baseColorFactor;
                if (bcf.size() == 4) {
                    for (int c = 0; c < 4; ++c) bc[c] = static_cast<float>(bcf[c]);
                }
                int t_idx = m.pbrMetallicRoughness.baseColorTexture.index;
                if (t_idx >= 0 && t_idx < static_cast<int>(tex_ids.size())) {
                    tex_id = tex_ids[t_idx];
                }
                double_sided = m.doubleSided;
                std::string tag = m.name + " " + key;
                std::transform(tag.begin(), tag.end(), tag.begin(), [](unsigned char c){ return static_cast<char>(std::tolower(c)); });
                if (m.alphaMode == "MASK") {
                    alpha_cutoff = (m.alphaCutoff > 0.0) ? static_cast<float>(m.alphaCutoff) : 0.38f;
                    double_sided = true;
                    // Auto-classify foliage species by material name or model key for 4-season control
                    if (tag.find("larch") != std::string::npos) foliage_kind = 2;
                    else if (tag.find("broadleaf") != std::string::npos || tag.find("birch") != std::string::npos ||
                             tag.find("beech") != std::string::npos || tag.find("bush") != std::string::npos ||
                             tag.find("maple") != std::string::npos || tag.find("oak") != std::string::npos ||
                             tag.find("willow") != std::string::npos || tag.find("sakura") != std::string::npos ||
                             tag.find("cherry") != std::string::npos || tag.find("shrub") != std::string::npos) foliage_kind = 3;
                    else if (tag.find("spruce") != std::string::npos || tag.find("pine") != std::string::npos ||
                             tag.find("latschen") != std::string::npos || tag.find("fir") != std::string::npos ||
                             tag.find("cedar") != std::string::npos || tag.find("cypress") != std::string::npos) foliage_kind = 1;
                    else if (tag.find("tree") != std::string::npos || tag.find("leaf") != std::string::npos ||
                             tag.find("leaves") != std::string::npos || tag.find("canopy") != std::string::npos ||
                             tag.find("foliage") != std::string::npos || tag.find("palm") != std::string::npos) foliage_kind = 3;
                }
                if (foliage_kind == 0) {
                    // Check rocks/cliffs FIRST so rock materials inside terrain/island GLBs NEVER get seasonal grass tinting
                    if (tag.find("rock") != std::string::npos || tag.find("stone") != std::string::npos ||
                        tag.find("boulder") != std::string::npos || tag.find("cliff") != std::string::npos ||
                        tag.find("crag") != std::string::npos || tag.find("limestone") != std::string::npos ||
                        tag.find("granite") != std::string::npos || tag.find("basalt") != std::string::npos) {
                        foliage_kind = 5;
                    } else if (tag.find("terrain") != std::string::npos || tag.find("ground") != std::string::npos ||
                        tag.find("meadow") != std::string::npos || tag.find("mountain") != std::string::npos ||
                        tag.find("island") != std::string::npos ||
                        tag.find("hill") != std::string::npos || tag.find("slope") != std::string::npos ||
                        tag.find("valley") != std::string::npos || tag.find("landscape") != std::string::npos ||
                        tag.find("land") != std::string::npos) {
                        foliage_kind = 4;
                    }
                }
            } else {
                std::string tag = key;
                std::transform(tag.begin(), tag.end(), tag.begin(), [](unsigned char c){ return static_cast<char>(std::tolower(c)); });
                if (tag.find("rock") != std::string::npos || tag.find("stone") != std::string::npos ||
                    tag.find("boulder") != std::string::npos || tag.find("cliff") != std::string::npos ||
                    tag.find("crag") != std::string::npos || tag.find("limestone") != std::string::npos ||
                    tag.find("granite") != std::string::npos || tag.find("basalt") != std::string::npos) {
                    foliage_kind = 5;
                } else if (tag.find("terrain") != std::string::npos || tag.find("ground") != std::string::npos ||
                    tag.find("meadow") != std::string::npos || tag.find("mountain") != std::string::npos ||
                    tag.find("island") != std::string::npos ||
                    tag.find("hill") != std::string::npos || tag.find("slope") != std::string::npos ||
                    tag.find("valley") != std::string::npos || tag.find("landscape") != std::string::npos ||
                    tag.find("land") != std::string::npos) {
                    foliage_kind = 4;
                }
            }

            if (mat_name.empty()) {
                mat_name = "Default";
            }
            BatchedBucket& bucket = findOrCreateBucket(tex_id, mat_name, bc, alpha_cutoff, double_sided, foliage_kind);
            uint32_t base_vtx = static_cast<uint32_t>(bucket.verts.size());
            bucket.verts.resize(base_vtx + pos_acc.count);

            for (size_t i = 0; i < pos_acc.count; ++i) {
                const float* p = reinterpret_cast<const float*>(pos_ptr + i * pos_stride);
                float wx = node_mat[0] * p[0] + node_mat[4] * p[1] + node_mat[8] * p[2] + node_mat[12];
                float wy = node_mat[1] * p[0] + node_mat[5] * p[1] + node_mat[9] * p[2] + node_mat[13];
                float wz = node_mat[2] * p[0] + node_mat[6] * p[1] + node_mat[10] * p[2] + node_mat[14];
                float sx = wx;
                float sy = -wz;
                float sz = wy;

                GlbVertex& v = bucket.verts[base_vtx + i];
                v.pos[0] = sx;
                v.pos[1] = sy;
                v.pos[2] = sz;
                gpu.bbox_min[0] = std::min(gpu.bbox_min[0], sx);
                gpu.bbox_min[1] = std::min(gpu.bbox_min[1], sy);
                gpu.bbox_min[2] = std::min(gpu.bbox_min[2], sz);
                gpu.bbox_max[0] = std::max(gpu.bbox_max[0], sx);
                gpu.bbox_max[1] = std::max(gpu.bbox_max[1], sy);
                gpu.bbox_max[2] = std::max(gpu.bbox_max[2], sz);

                if (nor_ptr) {
                    const float* n = reinterpret_cast<const float*>(nor_ptr + i * nor_stride);
                    float nwx = node_mat[0] * n[0] + node_mat[4] * n[1] + node_mat[8] * n[2];
                    float nwy = node_mat[1] * n[0] + node_mat[5] * n[1] + node_mat[9] * n[2];
                    float nwz = node_mat[2] * n[0] + node_mat[6] * n[1] + node_mat[10] * n[2];
                    float len = std::sqrt(nwx * nwx + nwy * nwy + nwz * nwz);
                    if (len > 1e-5f) { nwx /= len; nwy /= len; nwz /= len; }
                    v.nor[0] = nwx;
                    v.nor[1] = -nwz;
                    v.nor[2] = nwy;
                } else {
                    v.nor[0] = 0.0f;
                    v.nor[1] = 0.0f;
                    v.nor[2] = 1.0f;
                }

                if (uv_ptr) {
                    const float* u = reinterpret_cast<const float*>(uv_ptr + i * uv_stride);
                    v.uv[0] = u[0];
                    v.uv[1] = u[1];
                } else {
                    v.uv[0] = 0.0f;
                    v.uv[1] = 0.0f;
                }

                if (col_ptr) {
                    const uint8_t* cp = col_ptr + i * col_stride;
                    if (col_comp_type == TINYGLTF_COMPONENT_TYPE_FLOAT) {
                        const float* cf = reinterpret_cast<const float*>(cp);
                        v.col[0] = cf[0]; v.col[1] = cf[1]; v.col[2] = cf[2];
                    } else if (col_comp_type == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT) {
                        const uint16_t* cs = reinterpret_cast<const uint16_t*>(cp);
                        v.col[0] = cs[0] / 65535.0f; v.col[1] = cs[1] / 65535.0f; v.col[2] = cs[2] / 65535.0f;
                    } else {
                        v.col[0] = cp[0] / 255.0f; v.col[1] = cp[1] / 255.0f; v.col[2] = cp[2] / 255.0f;
                    }
                } else {
                    v.col[0] = 1.0f; v.col[1] = 1.0f; v.col[2] = 1.0f;
                }
            }

            if (prim.indices >= 0) {
                const auto& acc = model.accessors[prim.indices];
                const auto& bv = model.bufferViews[acc.bufferView];
                const uint8_t* ptr = model.buffers[bv.buffer].data.data() + bv.byteOffset + acc.byteOffset;
                size_t old_sz = bucket.indices.size();
                bucket.indices.resize(old_sz + acc.count);
                for (size_t i = 0; i < acc.count; ++i) {
                    uint32_t idx_val = 0;
                    if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT) {
                        idx_val = reinterpret_cast<const uint32_t*>(ptr)[i];
                    } else if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT) {
                        idx_val = reinterpret_cast<const uint16_t*>(ptr)[i];
                    } else {
                        idx_val = ptr[i];
                    }
                    bucket.indices[old_sz + i] = base_vtx + idx_val;
                }
            } else {
                size_t old_sz = bucket.indices.size();
                bucket.indices.resize(old_sz + pos_acc.count);
                for (size_t i = 0; i < pos_acc.count; ++i) {
                    bucket.indices[old_sz + i] = base_vtx + static_cast<uint32_t>(i);
                }
            }
        }
    };

    auto buildNodeMatrix = [](const tinygltf::Node& node, float out[16]) {
        if (node.matrix.size() == 16) {
            for (int i = 0; i < 16; ++i) out[i] = static_cast<float>(node.matrix[i]);
            return;
        }
        float sx = (node.scale.size() == 3) ? static_cast<float>(node.scale[0]) : 1.0f;
        float sy = (node.scale.size() == 3) ? static_cast<float>(node.scale[1]) : 1.0f;
        float sz = (node.scale.size() == 3) ? static_cast<float>(node.scale[2]) : 1.0f;
        float qx = (node.rotation.size() == 4) ? static_cast<float>(node.rotation[0]) : 0.0f;
        float qy = (node.rotation.size() == 4) ? static_cast<float>(node.rotation[1]) : 0.0f;
        float qz = (node.rotation.size() == 4) ? static_cast<float>(node.rotation[2]) : 0.0f;
        float qw = (node.rotation.size() == 4) ? static_cast<float>(node.rotation[3]) : 1.0f;
        float tx = (node.translation.size() == 3) ? static_cast<float>(node.translation[0]) : 0.0f;
        float ty = (node.translation.size() == 3) ? static_cast<float>(node.translation[1]) : 0.0f;
        float tz = (node.translation.size() == 3) ? static_cast<float>(node.translation[2]) : 0.0f;

        std::memset(out, 0, sizeof(float) * 16);
        out[0] = (1.0f - 2.0f * (qy * qy + qz * qz)) * sx;
        out[1] = (2.0f * (qx * qy + qz * qw)) * sx;
        out[2] = (2.0f * (qx * qz - qy * qw)) * sx;
        out[4] = (2.0f * (qx * qy - qz * qw)) * sy;
        out[5] = (1.0f - 2.0f * (qx * qx + qz * qz)) * sy;
        out[6] = (2.0f * (qy * qz + qx * qw)) * sy;
        out[8] = (2.0f * (qx * qz + qy * qw)) * sz;
        out[9] = (2.0f * (qy * qz - qx * qw)) * sz;
        out[10] = (1.0f - 2.0f * (qx * qx + qy * qy)) * sz;
        out[12] = tx;
        out[13] = ty;
        out[14] = tz;
        out[15] = 1.0f;
    };

    float identity[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    for (const auto& node : model.nodes) {
        if (node.mesh >= 0 && node.mesh < static_cast<int>(model.meshes.size())) {
            float node_mat[16];
            buildNodeMatrix(node, node_mat);
            processMesh(model.meshes[node.mesh], node_mat);
        }
    }
    if (buckets.empty()) {
        for (const auto& mesh : model.meshes) {
            processMesh(mesh, identity);
        }
    }

    for (const auto& b : buckets) {
        if (b.verts.empty() || b.indices.empty()) continue;
        GlbPrimitiveGpu gp;
        gp.tex_id = b.tex_id;
        gp.orig_tex_id = b.tex_id;
        gp.material_name = b.material_name;
        gp.alpha_cutoff = b.alpha_cutoff;
        gp.double_sided = b.double_sided;
        gp.foliage_kind = b.foliage_kind;
        for (int c = 0; c < 4; ++c) gp.base_color[c] = b.base_color[c];
        glGenVertexArrays(1, &gp.vao);
        glGenBuffers(1, &gp.vbo);
        glGenBuffers(1, &gp.ebo);
        glBindVertexArray(gp.vao);
        glBindBuffer(GL_ARRAY_BUFFER, gp.vbo);
        glBufferData(GL_ARRAY_BUFFER, b.verts.size() * sizeof(GlbVertex), b.verts.data(), GL_STATIC_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gp.ebo);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, b.indices.size() * sizeof(uint32_t), b.indices.data(), GL_STATIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(GlbVertex), (void*)offsetof(GlbVertex, pos));
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(GlbVertex), (void*)offsetof(GlbVertex, nor));
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(GlbVertex), (void*)offsetof(GlbVertex, uv));
        glEnableVertexAttribArray(3);
        glVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, sizeof(GlbVertex), (void*)offsetof(GlbVertex, col));
        // Bind shared instance VBO slots (locations 4..7 = mat4 model, location 8 = vec3 inst_tint)
        if (!st.inst_vbo) {
            glGenBuffers(1, &st.inst_vbo);
        }
        glBindBuffer(GL_ARRAY_BUFFER, st.inst_vbo);
        for (int col_i = 0; col_i < 4; ++col_i) {
            glEnableVertexAttribArray(4 + col_i);
            glVertexAttribPointer(4 + col_i, 4, GL_FLOAT, GL_FALSE, sizeof(GlbInstanceData), (void*)(offsetof(GlbInstanceData, model) + col_i * 4 * sizeof(float)));
            glVertexAttribDivisor(4 + col_i, 1);
        }
        glEnableVertexAttribArray(8);
        glVertexAttribPointer(8, 3, GL_FLOAT, GL_FALSE, sizeof(GlbInstanceData), (void*)offsetof(GlbInstanceData, tint));
        glVertexAttribDivisor(8, 1);
        gp.index_count = static_cast<GLsizei>(b.indices.size());
        if (gp.foliage_kind >= 1 && gp.foliage_kind <= 3) {
            gpu.has_foliage = true;
            gpu.is_plant = true;
        }
        gpu.primitives.push_back(gp);
    }
    if (!gpu.is_plant) {
        std::string lkey = key;
        std::transform(lkey.begin(), lkey.end(), lkey.begin(), [](unsigned char c){ return static_cast<char>(std::tolower(c)); });
        if (lkey.find("spruce") != std::string::npos || lkey.find("larch") != std::string::npos ||
            lkey.find("broadleaf") != std::string::npos || lkey.find("birch") != std::string::npos ||
            lkey.find("beech") != std::string::npos || lkey.find("pine") != std::string::npos ||
            lkey.find("latschen") != std::string::npos || lkey.find("shrub") != std::string::npos ||
            lkey.find("bush") != std::string::npos || lkey.find("tree") != std::string::npos ||
            lkey.find("palm") != std::string::npos || lkey.find("plant") != std::string::npos ||
            lkey.find("foliage") != std::string::npos || lkey.find("fern") != std::string::npos ||
            lkey.find("grass") != std::string::npos || lkey.find("flower") != std::string::npos) {
            gpu.is_plant = true;
        }
    }

    glPixelStorei(GL_UNPACK_ALIGNMENT, prev_unpack);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_tex));
    glActiveTexture(static_cast<GLenum>(prev_active));
    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prev_array_buf));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(prev_elem_buf));

    if (gpu.bbox_min[0] > gpu.bbox_max[0]) {
        gpu.bbox_min[0] = gpu.bbox_min[1] = gpu.bbox_min[2] = -0.5f;
        gpu.bbox_max[0] = gpu.bbox_max[1] = gpu.bbox_max[2] = 0.5f;
    }
    // Auto-classify large non-plant landscape meshes (>= 24m) as terrain (foliage_kind=4),
    // EXCEPT standalone rock/stone/boulder models which must stay rock (foliage_kind=5, never autumn-tinted!)
    const float span_x = gpu.bbox_max[0] - gpu.bbox_min[0];
    const float span_y = gpu.bbox_max[1] - gpu.bbox_min[1];
    std::string lkey_terr = key;
    std::transform(lkey_terr.begin(), lkey_terr.end(), lkey_terr.begin(), [](unsigned char c){ return static_cast<char>(std::tolower(c)); });
    const bool is_rock_asset =
        (lkey_terr.find("rock") != std::string::npos ||
         lkey_terr.find("stone") != std::string::npos ||
         lkey_terr.find("boulder") != std::string::npos ||
         lkey_terr.find("cliff") != std::string::npos ||
         lkey_terr.find("crag") != std::string::npos ||
         lkey_terr.find("limestone") != std::string::npos ||
         lkey_terr.find("granite") != std::string::npos ||
         lkey_terr.find("basalt") != std::string::npos);
    if (!gpu.is_plant && !gpu.has_foliage) {
        if (is_rock_asset) {
            for (auto& gp : gpu.primitives) {
                if (gp.foliage_kind == 0 || gp.foliage_kind == 4) gp.foliage_kind = 5;
            }
        } else if (std::max(span_x, span_y) >= 24.0f) {
            for (auto& gp : gpu.primitives) {
                if (gp.foliage_kind == 0) gp.foliage_kind = 4;
            }
        }
    }
    st.gpu_models[key] = std::move(gpu);
}

struct SeasonFoliagePalette {
    float dark[3];
    float light[3];
    float snow_dust;
    float bl_alpha_cutoff;
};

// Authentic Wolfgangsee 4-Season Foliage Palettes (0=Spring, 1=Summer, 2=Autumn, 3=Winter)
void getSeasonFoliageParams(int season_mode, int foliage_kind, SeasonFoliagePalette& out) {
    const int s = std::clamp(season_mode, 0, 3);
    out.bl_alpha_cutoff = (s == 3) ? 0.74f : (s == 2 ? 0.44f : 0.38f);
    if (foliage_kind == 1) { // Norway Spruce / Latschen Pine (warm olive-gold autumn tint so whole forest responds to Autumn)
        static const float kDark[4][3]  = {{0.055f,0.165f,0.086f},{0.047f,0.141f,0.078f},{0.245f,0.205f,0.055f},{0.043f,0.110f,0.094f}};
        static const float kLight[4][3] = {{0.231f,0.471f,0.220f},{0.184f,0.376f,0.204f},{0.620f,0.485f,0.140f},{0.153f,0.259f,0.235f}};
        static const float kSnow[4]     = {0.0f, 0.0f, 0.0f, 0.0f};
        std::memcpy(out.dark, kDark[s], sizeof(out.dark));
        std::memcpy(out.light, kLight[s], sizeof(out.light));
        out.snow_dust = kSnow[s];
    } else if (foliage_kind == 2) { // European Larch
        static const float kDark[4][3]  = {{0.188f,0.345f,0.094f},{0.137f,0.239f,0.078f},{0.541f,0.282f,0.031f},{0.259f,0.220f,0.188f}};
        static const float kLight[4][3] = {{0.608f,0.839f,0.251f},{0.420f,0.580f,0.196f},{0.961f,0.722f,0.133f},{0.549f,0.502f,0.455f}};
        static const float kSnow[4]     = {0.0f, 0.0f, 0.0f, 0.0f};
        std::memcpy(out.dark, kDark[s], sizeof(out.dark));
        std::memcpy(out.light, kLight[s], sizeof(out.light));
        out.snow_dust = kSnow[s];
    } else { // European Beech / Silver Birch / Broadleaf Shrub
        static const float kDark[4][3]  = {{0.157f,0.353f,0.110f},{0.102f,0.239f,0.078f},{0.490f,0.110f,0.047f},{0.290f,0.259f,0.235f}};
        static const float kLight[4][3] = {{0.557f,0.878f,0.298f},{0.345f,0.588f,0.204f},{0.941f,0.408f,0.102f},{0.580f,0.549f,0.525f}};
        static const float kSnow[4]     = {0.0f, 0.0f, 0.0f, 0.0f};
        std::memcpy(out.dark, kDark[s], sizeof(out.dark));
        std::memcpy(out.light, kLight[s], sizeof(out.light));
        out.snow_dust = kSnow[s];
    }
}

float hashPosSeed(float x, float y) {
    float s = std::sin(x * 12.9898f + y * 78.233f) * 43758.5453f;
    return s - std::floor(s);
}

} // namespace

void setInRealmGlbSeason(int season_mode) {
    auto& st = glbState();
    std::lock_guard<std::mutex> lk(st.pending_mtx);
    st.season_mode = std::clamp(season_mode, 0, 3);
}

void randomizeInRealmGlbSeasonColors() {
    auto& st = glbState();
    std::lock_guard<std::mutex> lk(st.pending_mtx);
    static uint32_t s_rng = 0x5A17C391u;
    s_rng = s_rng * 1664525u + 1013904223u;
    int next_seed = static_cast<int>((s_rng >> 8) % 99991u) + 1;
    if (next_seed == st.season_color_seed) next_seed = (next_seed % 99991) + 1;
    st.season_color_seed = next_seed;
}

void setInRealmGlbSeasonColorSeed(int seed) {
    auto& st = glbState();
    std::lock_guard<std::mutex> lk(st.pending_mtx);
    st.season_color_seed = std::max(0, seed);
}

int getInRealmGlbSeasonColorSeed() {
    auto& st = glbState();
    std::lock_guard<std::mutex> lk(st.pending_mtx);
    return st.season_color_seed;
}

void setInRealmGlbSeasonStrength(float strength) {
    auto& st = glbState();
    std::lock_guard<std::mutex> lk(st.pending_mtx);
    st.season_strength = std::clamp(strength, 0.0f, 1.0f);
}

float getInRealmGlbSeasonStrength() {
    auto& st = glbState();
    std::lock_guard<std::mutex> lk(st.pending_mtx);
    return st.season_strength;
}

void setInRealmGlbSunDir(const float dir[3]) {
    if (!dir) return;
    auto& st = glbState();
    std::lock_guard<std::mutex> lk(st.pending_mtx);
    st.sun_dir[0] = dir[0];
    st.sun_dir[1] = dir[1];
    st.sun_dir[2] = dir[2];
}

void setInRealmGlbWindStrength(float strength) {
    auto& st = glbState();
    std::lock_guard<std::mutex> lk(st.pending_mtx);
    st.wind_strength = std::clamp(strength, 0.0f, 3.0f);
}

float getInRealmGlbWindStrength() {
    auto& st = glbState();
    std::lock_guard<std::mutex> lk(st.pending_mtx);
    return st.wind_strength;
}

void setInRealmGlbFoliageScale(float scale) {
    auto& st = glbState();
    std::lock_guard<std::mutex> lk(st.pending_mtx);
    st.foliage_scale = std::clamp(scale, 0.40f, 2.50f);
}

float getInRealmGlbFoliageScale() {
    auto& st = glbState();
    std::lock_guard<std::mutex> lk(st.pending_mtx);
    return st.foliage_scale;
}

void setInRealmGlbWaterLevelZ(float z) {
    auto& st = glbState();
    std::lock_guard<std::mutex> lk(st.pending_mtx);
    st.water_level_z = z;
}

InRealmSceneBuilder::~InRealmSceneBuilder() = default;

void InRealmSceneBuilder::setAnchorPosition(const std::array<float, 3>& anchor) {
    std::lock_guard<std::mutex> lk(mtx_);
    anchor_pos_ = anchor;
}

std::array<float, 3> InRealmSceneBuilder::anchorPosition() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return anchor_pos_;
}

bool InRealmSceneBuilder::loadCloudModel(
    const std::string& id,
    const std::string& name,
    const std::string& cloud_asset_path,
    const std::vector<uint8_t>& glb_bytes,
    const std::array<float, 3>& pos,
    const std::array<float, 4>& quat_xyzw,
    const std::array<float, 3>& scl,
    std::string& out_error)
{
    // Share GPU mesh & textures across all instances within the same scene load epoch,
    // while ensuring ZIP replacements / scene reloads never reuse stale GPU meshes of the same filename.
    std::string key;
    bool already_loaded = false;
    {
        auto& st = glbState();
        std::lock_guard<std::mutex> plk(st.pending_mtx);
        if (cloud_asset_path.rfind("plantpack:", 0) == 0) {
            key = cloud_asset_path;
        } else {
            key = "cloud:" + std::to_string(st.cloud_load_epoch) + ":" + cloud_asset_path;
        }
        already_loaded = (st.pending_models.find(key) != st.pending_models.end()) ||
                         (st.gpu_models.find(key) != st.gpu_models.end());
    }
    if (!already_loaded && !glb_bytes.empty()) {
        tinygltf::TinyGLTF loader;
        tinygltf::Model model;
        std::string err, warn;
        if (!loader.LoadBinaryFromMemory(&model, &err, &warn, glb_bytes.data(), static_cast<unsigned int>(glb_bytes.size()))) {
            out_error = "GLB parse failed: " + err;
            return false;
        }
        auto& st = glbState();
        std::lock_guard<std::mutex> plk(st.pending_mtx);
        st.pending_models[key] = std::move(model);
    }

    const float qx = quat_xyzw[0], qy = quat_xyzw[1], qz = quat_xyzw[2], qw = quat_xyzw[3];
    const float roll_rad = std::atan2(
        2.0f * (qw * qx + qy * qz),
        1.0f - 2.0f * (qx * qx + qy * qy)
    );
    const float sinp = std::clamp(2.0f * (qw * qy - qz * qx), -1.0f, 1.0f);
    const float pitch_rad = std::asin(sinp);
    const float yaw_rad = std::atan2(
        2.0f * (qw * qz + qx * qy),
        1.0f - 2.0f * (qy * qy + qz * qz)
    );
    const float kRad2Deg = 180.0f / 3.1415926535f;

    std::lock_guard<std::mutex> lk(mtx_);
    items_.erase(
        std::remove_if(items_.begin(), items_.end(), [&](const SceneBuilderItem& existing) {
            return existing.id == id && !existing.cloud_asset_path.empty() && existing.local_glb_path.empty();
        }),
        items_.end()
    );
    SceneBuilderItem item;
    item.id = id;
    item.name = name.empty() ? id : name;
    item.kind = "glb";
    item.cloud_asset_path = cloud_asset_path;
    item.position = pos;
    item.rotation_deg = {roll_rad * kRad2Deg, pitch_rad * kRad2Deg, yaw_rad * kRad2Deg};
    item.scale = scl;
    item.model_key = key;
    items_.push_back(std::move(item));
    return true;
}

void InRealmSceneBuilder::clearCloudModels() {
    std::lock_guard<std::mutex> lk(mtx_);
    // Preserve Private Plant Pack models ("plantpack:*") so Public Scene reloads & Private Scene coexist!
    items_.erase(
        std::remove_if(items_.begin(), items_.end(), [](const SceneBuilderItem& it) {
            if (it.id.rfind("plantpack:", 0) == 0) return false;
            // Clear every cloud-loaded scene model even when resolved via local disk cache!
            return !it.cloud_asset_path.empty();
        }),
        items_.end()
    );
    if (selected_index_ >= static_cast<int>(items_.size())) {
        selected_index_ = items_.empty() ? -1 : static_cast<int>(items_.size()) - 1;
    }
    setGlbHeightmapForWater(0, 0.0f, 0.0f, 1.0f);
    {
        auto& st = glbState();
        std::lock_guard<std::mutex> plk(st.pending_mtx);
        ++st.cloud_load_epoch;
        st.prune_unused_gpu = true;
    }
}

void clearInRealmPlantPackModels(InRealmSceneBuilder& builder) {
    const auto snap = builder.itemsSnapshot();
    for (int i = static_cast<int>(snap.size()) - 1; i >= 0; --i) {
        if (snap[i].id.rfind("plantpack:", 0) == 0) {
            builder.selectIndex(i);
            builder.removeSelected();
        }
    }
}

void InRealmSceneBuilder::setCurrentCloudScene(const std::string& scene_id, const std::string& water_asset_path) {
    std::lock_guard<std::mutex> lk(mtx_);
    current_scene_id_ = scene_id;
    current_water_path_ = water_asset_path;
}

std::string InRealmSceneBuilder::currentCloudSceneId() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return current_scene_id_;
}

int InRealmSceneBuilder::addLocalGlb(const std::string& file_path, const std::array<float, 3>& world_pos, std::string& out_error) {
    tinygltf::TinyGLTF loader;
    tinygltf::Model model;
    std::string err, warn;
    if (!loader.LoadBinaryFromFile(&model, &err, &warn, file_path)) {
        out_error = "Failed to load GLB: " + err;
        return -1;
    }

    const std::string key = "local:" + file_path;
    {
        auto& st = glbState();
        std::lock_guard<std::mutex> plk(st.pending_mtx);
        st.pending_models[key] = std::move(model);
    }

    std::lock_guard<std::mutex> lk(mtx_);
    SceneBuilderItem item;
    item.id = "obj_" + std::to_string(next_id_++);
    item.name = std::filesystem::path(file_path).stem().string();
    item.kind = "glb";
    item.local_glb_path = file_path;
    const float dx = world_pos[0] - anchor_pos_[0];
    const float dy = world_pos[1] - anchor_pos_[1];
    const float dz = world_pos[2] - anchor_pos_[2];
    const float c = std::cos(-world_yaw_rad_);
    const float s = std::sin(-world_yaw_rad_);
    item.position = {dx * c - dy * s, dx * s + dy * c, dz};
    item.model_key = key;
    items_.push_back(std::move(item));
    selected_index_ = static_cast<int>(items_.size()) - 1;
    return selected_index_;
}

int InRealmSceneBuilder::addPlaceholder(const std::string& kind, const std::array<float, 3>& world_pos) {
    std::lock_guard<std::mutex> lk(mtx_);
    SceneBuilderItem item;
    uint32_t num = next_id_++;
    item.id = kind + "_" + std::to_string(num);
    item.name = kind + " #" + std::to_string(num);
    item.kind = kind;
    item.position = {
        world_pos[0] - anchor_pos_[0],
        world_pos[1] - anchor_pos_[1],
        world_pos[2] - anchor_pos_[2]
    };
    items_.push_back(std::move(item));
    selected_index_ = static_cast<int>(items_.size()) - 1;
    return selected_index_;
}

bool InRealmSceneBuilder::attachGlbToSelected(const std::string& file_path, std::string& out_error) {
    tinygltf::TinyGLTF loader;
    tinygltf::Model model;
    std::string err, warn;
    if (!loader.LoadBinaryFromFile(&model, &err, &warn, file_path)) {
        out_error = "Failed to load GLB: " + err;
        return false;
    }
    const std::string key = "local:" + file_path;
    {
        auto& st = glbState();
        std::lock_guard<std::mutex> plk(st.pending_mtx);
        st.pending_models[key] = std::move(model);
    }

    std::lock_guard<std::mutex> lk(mtx_);
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) {
        out_error = "No item selected";
        return false;
    }
    items_[selected_index_].local_glb_path = file_path;
    items_[selected_index_].model_key = key;
    items_[selected_index_].kind = "glb";
    return true;
}

bool InRealmSceneBuilder::removeSelected() {
    std::lock_guard<std::mutex> lk(mtx_);
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) return false;
    items_.erase(items_.begin() + selected_index_);
    if (items_.empty()) selected_index_ = -1;
    else if (selected_index_ >= static_cast<int>(items_.size())) selected_index_ = static_cast<int>(items_.size()) - 1;
    return true;
}

namespace {

std::string siblingGroupKey(const SceneBuilderItem& item) {
    if (!item.owned_item_id.empty()) return "owned:" + item.owned_item_id;
    if (!item.model_key.empty()) return "model:" + item.model_key;
    if (!item.cloud_asset_path.empty()) return "cloud:" + item.cloud_asset_path;
    if (!item.local_glb_path.empty()) return "local:" + item.local_glb_path;
    return "kind:" + item.kind;
}

} // namespace

int InRealmSceneBuilder::duplicateSelected(float offset_x, float offset_y, float offset_z, std::string* out_error) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) {
        if (out_error) *out_error = "Nothing selected";
        return -1;
    }
    const SceneBuilderItem& src = items_[selected_index_];
    if (!src.allow_copy) {
        if (out_error) *out_error = "Item is no-copy";
        return -1;
    }
    SceneBuilderItem copy = src;
    const std::string prefix = src.kind.empty() ? "obj" : src.kind;
    copy.id = prefix + "_" + std::to_string(next_id_++);
    copy.position[0] += offset_x;
    copy.position[1] += offset_y;
    copy.position[2] += offset_z;
    items_.push_back(std::move(copy));
    selected_index_ = static_cast<int>(items_.size()) - 1;
    return selected_index_;
}

std::vector<int> InRealmSceneBuilder::siblingIndicesForSelected() const {
    std::lock_guard<std::mutex> lk(mtx_);
    std::vector<int> siblings;
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) {
        return siblings;
    }
    const std::string key = siblingGroupKey(items_[selected_index_]);
    for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
        if (siblingGroupKey(items_[i]) == key) {
            siblings.push_back(i);
        }
    }
    return siblings;
}

bool InRealmSceneBuilder::isSelectedCopyable() const {
    std::lock_guard<std::mutex> lk(mtx_);
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) {
        return false;
    }
    return items_[selected_index_].allow_copy;
}

void InRealmSceneBuilder::selectIndex(int idx) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (idx >= 0 && idx < static_cast<int>(items_.size())) selected_index_ = idx;
}

int InRealmSceneBuilder::selectedIndex() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return selected_index_;
}

std::vector<std::string> InRealmSceneBuilder::selectedMaterialNames() const {
    std::string mkey;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) {
            return {};
        }
        mkey = items_[selected_index_].model_key;
    }
    if (mkey.empty()) return {};
    auto& st = glbState();
    auto it = st.gpu_models.find(mkey);
    if (it == st.gpu_models.end()) return {};
    std::vector<std::string> names;
    names.reserve(it->second.primitives.size());
    for (size_t i = 0; i < it->second.primitives.size(); ++i) {
        const auto& gp = it->second.primitives[i];
        names.push_back(gp.material_name.empty() ? ("Material #" + std::to_string(i)) : gp.material_name);
    }
    return names;
}

bool InRealmSceneBuilder::replaceSelectedMaterialTexture(
    int material_index,
    const std::string& image_path,
    std::string& out_error)
{
    std::string mkey;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) {
            out_error = "No object selected.";
            return false;
        }
        mkey = items_[selected_index_].model_key;
    }
    if (mkey.empty()) {
        out_error = "Selected object has no GLB model.";
        return false;
    }
    int w = 0, h = 0, comp = 0;
    unsigned char* pixels = stbi_load(image_path.c_str(), &w, &h, &comp, 4);
    if (!pixels || w <= 0 || h <= 0) {
        if (pixels) stbi_image_free(pixels);
        out_error = "Failed to load image (use PNG/JPG/BMP/TGA).";
        return false;
    }
    GlbRenderState::PendingTexOverride op;
    op.model_key = mkey;
    op.material_index = material_index;
    op.reset = false;
    op.width = w;
    op.height = h;
    op.rgba.assign(pixels, pixels + static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    stbi_image_free(pixels);

    auto& st = glbState();
    {
        std::lock_guard<std::mutex> plk(st.pending_mtx);
        st.pending_tex_overrides.push_back(std::move(op));
    }
    return true;
}

bool InRealmSceneBuilder::resetSelectedMaterialTexture(int material_index) {
    std::string mkey;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) {
            return false;
        }
        mkey = items_[selected_index_].model_key;
    }
    if (mkey.empty()) return false;
    GlbRenderState::PendingTexOverride op;
    op.model_key = mkey;
    op.material_index = material_index;
    op.reset = true;
    auto& st = glbState();
    {
        std::lock_guard<std::mutex> plk(st.pending_mtx);
        st.pending_tex_overrides.push_back(std::move(op));
    }
    return true;
}

void InRealmSceneBuilder::moveSelected(float dx, float dy, float dz) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) return;
    items_[selected_index_].position[0] += dx;
    items_[selected_index_].position[1] += dy;
    items_[selected_index_].position[2] += dz;
}

void InRealmSceneBuilder::rotateSelectedYaw(float delta_deg) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) return;
    items_[selected_index_].rotation_deg[2] += delta_deg;
}

void InRealmSceneBuilder::scaleSelected(float delta) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) return;
    auto& s = items_[selected_index_].scale;
    s[0] = std::max(0.05f, s[0] + delta);
    s[1] = std::max(0.05f, s[1] + delta);
    s[2] = std::max(0.05f, s[2] + delta);
}

void InRealmSceneBuilder::moveSelectedToWorld(const std::array<float, 3>& world_pos) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) return;
    const float dx = world_pos[0] - anchor_pos_[0];
    const float dy = world_pos[1] - anchor_pos_[1];
    const float dz = world_pos[2] - anchor_pos_[2];
    const float c = std::cos(-world_yaw_rad_);
    const float s = std::sin(-world_yaw_rad_);
    items_[selected_index_].position = {dx * c - dy * s, dx * s + dy * c, dz};
}

void InRealmSceneBuilder::setWorldYawRad(float yaw_rad) {
    std::lock_guard<std::mutex> lk(mtx_);
    world_yaw_rad_ = yaw_rad;
}

float InRealmSceneBuilder::worldYawRad() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return world_yaw_rad_;
}

void InRealmSceneBuilder::moveSceneAnchor(float dx, float dy, float dz) {
    std::lock_guard<std::mutex> lk(mtx_);
    anchor_pos_[0] += dx;
    anchor_pos_[1] += dy;
    anchor_pos_[2] += dz;
}

void InRealmSceneBuilder::setRootPointXY(float world_x, float world_y) {
    std::lock_guard<std::mutex> lk(mtx_);
    const float dwx = world_x - anchor_pos_[0];
    const float dwy = world_y - anchor_pos_[1];
    const float c = std::cos(-world_yaw_rad_);
    const float s = std::sin(-world_yaw_rad_);
    const float dlx = dwx * c - dwy * s;
    const float dly = dwx * s + dwy * c;
    anchor_pos_[0] = world_x;
    anchor_pos_[1] = world_y;
    for (auto& item : items_) {
        item.position[0] -= dlx;
        item.position[1] -= dly;
    }
}

void InRealmSceneBuilder::setRootPointXYZ(float world_x, float world_y, float world_z) {
    std::lock_guard<std::mutex> lk(mtx_);
    const float dwx = world_x - anchor_pos_[0];
    const float dwy = world_y - anchor_pos_[1];
    const float dwz = world_z - anchor_pos_[2];
    const float c = std::cos(-world_yaw_rad_);
    const float s = std::sin(-world_yaw_rad_);
    const float dlx = dwx * c - dwy * s;
    const float dly = dwx * s + dwy * c;
    anchor_pos_[0] = world_x;
    anchor_pos_[1] = world_y;
    anchor_pos_[2] = world_z;
    for (auto& item : items_) {
        item.position[0] -= dlx;
        item.position[1] -= dly;
        item.position[2] -= dwz;
    }
}

void InRealmSceneBuilder::setRootMarkerVisible(bool visible) {
    std::lock_guard<std::mutex> lk(mtx_);
    root_marker_visible_ = visible;
}

void InRealmSceneBuilder::rotateSceneYaw(float delta_deg) {
    std::lock_guard<std::mutex> lk(mtx_);
    world_yaw_rad_ += delta_deg * (3.14159265358979323846f / 180.0f);
}

std::vector<SceneBuilderItem> InRealmSceneBuilder::itemsSnapshot() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return items_;
}

struct GlbHeightmapState {
    static constexpr int kSize = 512;
    static constexpr float kHalfExtent = 256.0f; // 512m x 512m coverage (1.0m/texel, 4x faster readback)
    GLuint fbo = 0;
    GLuint height_tex = 0;
    GLuint albedo_tex = 0; // GL_RGBA8 top-down terrain albedo for seamless grass root color blending
    GLuint auto_flow_tex = 0;
    GLuint depth_rb = 0;
    GLuint prog = 0;
    GLint u_model = -1;
    GLint u_bounds = -1;
    GLint u_z_range = -1;
    GLint u_has_tex = -1;
    GLint u_tex = -1;
    GLint u_base_color = -1;
    bool attempted = false;
    uint64_t baked_hash = 0;
    mutable std::mutex cpu_mtx;
    std::vector<float> cpu_heights;
    float cpu_center_x = 0.0f;
    float cpu_center_y = 0.0f;
    bool cpu_valid = false;
};

GlbHeightmapState& glbHeightmapState() {
    static GlbHeightmapState hm;
    return hm;
}

const char* kGlbHeightVS = R"GLSL(
#version 330 core
layout(location = 0) in vec3 a_pos;
layout(location = 2) in vec2 a_uv;
layout(location = 3) in vec3 a_col;
uniform mat4 u_model;
uniform vec3 u_bounds;  // xy = center_xy, z = half_extent
uniform vec2 u_z_range; // x = z_bot, y = z_top
out float v_world_z;
out vec2 v_uv;
out vec3 v_col;
void main() {
    vec4 wp = u_model * vec4(a_pos, 1.0);
    v_world_z = wp.z;
    v_uv = a_uv;
    v_col = a_col;
    vec2 ndc_xy = (wp.xy - u_bounds.xy) / max(u_bounds.z, 1.0);
    // Higher world Z -> smaller depth so GL_LESS keeps the top-most GLB surface
    float t = clamp((u_z_range.y - wp.z) / max(u_z_range.y - u_z_range.x, 1.0), 0.0, 1.0);
    float ndc_z = t * 2.0 - 1.0;
    gl_Position = vec4(ndc_xy, ndc_z, 1.0);
}
)GLSL";

const char* kGlbHeightFS = R"GLSL(
#version 330 core
in float v_world_z;
in vec2 v_uv;
in vec3 v_col;
uniform int u_has_tex;
uniform sampler2D u_tex;
uniform vec4 u_base_color;
layout(location = 0) out float frag_height;
layout(location = 1) out vec4 frag_albedo;
void main() {
    vec4 tex = (u_has_tex != 0) ? texture(u_tex, v_uv) : vec4(1.0);
    if (tex.a < 0.35) {
        discard;
    }
    vec3 col = tex.rgb * u_base_color.rgb * v_col;
    frag_height = v_world_z;
    frag_albedo = vec4(clamp(col, 0.0, 1.0), 1.0);
}
)GLSL";

bool ensureGlbHeightmapResources() {
    auto& hm = glbHeightmapState();
    if (hm.prog && hm.fbo && hm.height_tex && hm.albedo_tex) return true;
    if (hm.attempted) return false;
    hm.attempted = true;

    GLuint vs = compileStage(GL_VERTEX_SHADER, kGlbHeightVS);
    GLuint fs = compileStage(GL_FRAGMENT_SHADER, kGlbHeightFS);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return false;
    }
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = GL_FALSE;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        glDeleteProgram(prog);
        return false;
    }
    hm.prog = prog;
    hm.u_model = glGetUniformLocation(prog, "u_model");
    hm.u_bounds = glGetUniformLocation(prog, "u_bounds");
    hm.u_z_range = glGetUniformLocation(prog, "u_z_range");
    hm.u_has_tex = glGetUniformLocation(prog, "u_has_tex");
    hm.u_tex = glGetUniformLocation(prog, "u_tex");
    hm.u_base_color = glGetUniformLocation(prog, "u_base_color");

    GLint prev_fbo = 0, prev_tex = 0, prev_rb = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
    glGetIntegerv(GL_RENDERBUFFER_BINDING, &prev_rb);

    glGenTextures(1, &hm.height_tex);
    glBindTexture(GL_TEXTURE_2D, hm.height_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, GlbHeightmapState::kSize, GlbHeightmapState::kSize, 0, GL_RED, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glGenTextures(1, &hm.albedo_tex);
    glBindTexture(GL_TEXTURE_2D, hm.albedo_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GlbHeightmapState::kSize, GlbHeightmapState::kSize, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glGenRenderbuffers(1, &hm.depth_rb);
    glBindRenderbuffer(GL_RENDERBUFFER, hm.depth_rb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, GlbHeightmapState::kSize, GlbHeightmapState::kSize);

    glGenFramebuffers(1, &hm.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, hm.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, hm.height_tex, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, hm.albedo_tex, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, hm.depth_rb);
    const GLenum draw_bufs[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    glDrawBuffers(2, draw_bufs);
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_tex));
    glBindRenderbuffer(GL_RENDERBUFFER, static_cast<GLuint>(prev_rb));
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        LL_WARNS("InRealm") << "GLB heightmap+albedo MRT FBO incomplete: " << status << LL_ENDL;
        return false;
    }
    return true;
}

uint64_t computeGlbSceneHash(
    const std::vector<SceneBuilderItem>& items,
    const std::array<float, 3>& anchor,
    float world_yaw_rad,
    size_t loaded_model_count)
{
    uint64_t h = 14695981039346656037ULL;
    auto mix = [&](uint64_t v) {
        h ^= v;
        h *= 1099511628211ULL;
    };
    auto mixf = [&](float f) {
        uint32_t bits = 0;
        std::memcpy(&bits, &f, sizeof(bits));
        mix(bits);
    };
    mix(static_cast<uint64_t>(items.size()));
    mix(static_cast<uint64_t>(loaded_model_count));
    mixf(anchor[0]); mixf(anchor[1]); mixf(anchor[2]);
    mixf(world_yaw_rad);
    for (const auto& it : items) {
        for (char c : it.model_key) mix(static_cast<uint8_t>(c));
        mixf(it.position[0]); mixf(it.position[1]); mixf(it.position[2]);
        mixf(it.rotation_deg[0]); mixf(it.rotation_deg[1]); mixf(it.rotation_deg[2]);
        mixf(it.scale[0]); mixf(it.scale[1]); mixf(it.scale[2]);
    }
    return h ? h : 1ULL;
}

void bakeGlbHeightmapIfNeeded(
    const std::vector<SceneBuilderItem>& items,
    const std::array<float, 3>& anchor,
    float world_yaw_rad)
{
    auto& st = glbState();
    size_t ready_count = 0;
    for (const auto& item : items) {
        if (!item.model_key.empty() && st.gpu_models.find(item.model_key) != st.gpu_models.end()) {
            ++ready_count;
        }
    }
    if (ready_count == 0) {
        setGlbHeightmapForWater(0, 0.0f, 0.0f, 1.0f);
        auto& hm = glbHeightmapState();
        std::lock_guard<std::mutex> lk(hm.cpu_mtx);
        hm.cpu_valid = false;
        return;
    }
    if (!ensureGlbHeightmapResources()) {
        return;
    }
    auto& hm = glbHeightmapState();
    const uint64_t scene_hash = computeGlbSceneHash(items, anchor, world_yaw_rad, ready_count) ^ (st.cloud_load_epoch * 0x9e3779b97f4a7c15ULL);
    if (scene_hash == hm.baked_hash) {
        setGlbHeightmapForWater(hm.height_tex, anchor[0], anchor[1], GlbHeightmapState::kHalfExtent);
        return;
    }
    // Avoid baking 10+ times while GLBs are still streaming in, and debounce 0.25s while dragging scene position
    bool has_pending = false;
    {
        std::lock_guard<std::mutex> plk(st.pending_mtx);
        has_pending = !st.pending_models.empty();
    }
    if (has_pending) {
        if (hm.height_tex) {
            setGlbHeightmapForWater(hm.height_tex, anchor[0], anchor[1], GlbHeightmapState::kHalfExtent);
        }
        return;
    }
    static uint64_t s_debounce_hash = 0;
    static std::chrono::steady_clock::time_point s_debounce_since = std::chrono::steady_clock::now();
    // Always defer heightmap bake 2.5s after scene/models settle so initial entry never freezes
    {
        const auto now_tp = std::chrono::steady_clock::now();
        if (scene_hash != s_debounce_hash) {
            s_debounce_hash = scene_hash;
            s_debounce_since = now_tp;
            if (hm.height_tex) {
                setGlbHeightmapForWater(hm.height_tex, anchor[0], anchor[1], GlbHeightmapState::kHalfExtent);
            }
            return;
        }
        if (std::chrono::duration<float>(now_tp - s_debounce_since).count() < 2.5f) {
            if (hm.height_tex) {
                setGlbHeightmapForWater(hm.height_tex, anchor[0], anchor[1], GlbHeightmapState::kHalfExtent);
            }
            return;
        }
    }

    GLint prev_fbo = 0, prev_prog = 0, prev_vao = 0, prev_active = 0, prev_tex0 = 0;
    GLint prev_vp[4] = {0, 0, 0, 0};
    GLfloat prev_clear[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    GLboolean prev_depth = glIsEnabled(GL_DEPTH_TEST);
    GLboolean prev_cull = glIsEnabled(GL_CULL_FACE);
    GLboolean prev_blend = glIsEnabled(GL_BLEND);
    GLboolean prev_depth_mask = GL_TRUE;
    GLint prev_depth_func = GL_LESS;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex0);
    glGetIntegerv(GL_VIEWPORT, prev_vp);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, prev_clear);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &prev_depth_mask);
    glGetIntegerv(GL_DEPTH_FUNC, &prev_depth_func);

    glBindFramebuffer(GL_FRAMEBUFFER, hm.fbo);
    const GLenum draw_bufs[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    glDrawBuffers(2, draw_bufs);
    glViewport(0, 0, GlbHeightmapState::kSize, GlbHeightmapState::kSize);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LESS);
    const GLfloat clear_h[4] = {-100000.0f, 0.0f, 0.0f, 1.0f};
    const GLfloat clear_a[4] = {0.28f, 0.40f, 0.16f, 1.0f};
    glClearBufferfv(GL_COLOR, 0, clear_h);
    glClearBufferfv(GL_COLOR, 1, clear_a);
    glClear(GL_DEPTH_BUFFER_BIT);

    glUseProgram(hm.prog);
    glUniform3f(hm.u_bounds, anchor[0], anchor[1], GlbHeightmapState::kHalfExtent);
    glUniform2f(hm.u_z_range, anchor[2] - 200.0f, anchor[2] + 500.0f);
    glUniform1i(hm.u_tex, 0);

    const float cos_wy = std::cos(world_yaw_rad);
    const float sin_wy = std::sin(world_yaw_rad);
    const float world_yaw_deg = world_yaw_rad * (180.0f / 3.14159265358979323846f);

    for (const auto& item : items) {
        if (item.model_key.empty()) continue;
        auto it = st.gpu_models.find(item.model_key);
        if (it == st.gpu_models.end()) continue;
        // Skip tree/bush canopies so ground heightmap & terrain albedo stay clean under trees
        if (it->second.is_plant) continue;
        std::array<float, 3> wpos = {
            anchor[0] + (item.position[0] * cos_wy - item.position[1] * sin_wy),
            anchor[1] + (item.position[0] * sin_wy + item.position[1] * cos_wy),
            anchor[2] + item.position[2]
        };
        std::array<float, 3> wrot = {
            item.rotation_deg[0],
            item.rotation_deg[1],
            item.rotation_deg[2] + world_yaw_deg
        };
        float model_mat[16];
        buildTransformMatrix(wpos, wrot, item.scale, model_mat);
        glUniformMatrix4fv(hm.u_model, 1, GL_FALSE, model_mat);
        for (const auto& gp : it->second.primitives) {
            glUniform4fv(hm.u_base_color, 1, gp.base_color);
            glUniform1i(hm.u_has_tex, gp.tex_id != 0 ? 1 : 0);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, gp.tex_id);
            glBindVertexArray(gp.vao);
            glDrawElements(GL_TRIANGLES, gp.index_count, GL_UNSIGNED_INT, nullptr);
        }
    }

    // Read back baked top-down GLB heightmap to CPU for Surface Walk collision sampling
    {
        std::vector<float> tmp(static_cast<size_t>(GlbHeightmapState::kSize) * GlbHeightmapState::kSize, -100000.0f);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glReadPixels(0, 0, GlbHeightmapState::kSize, GlbHeightmapState::kSize, GL_RED, GL_FLOAT, tmp.data());
        float min_z = 1e9f, max_z = -1e9f;
        int valid_px = 0;
        for (float v : tmp) {
            if (v > -5000.0f) {
                ++valid_px;
                if (v < min_z) min_z = v;
                if (v > max_z) max_z = v;
            }
        }
        LL_INFOS("InRealm") << "Baked GLB CPU heightmap: valid_px=" << valid_px
                            << " z=[" << min_z << ", " << max_z << "] center=("
                            << anchor[0] << ", " << anchor[1] << ")" << LL_ENDL;
        std::lock_guard<std::mutex> lk(hm.cpu_mtx);
        hm.cpu_heights.swap(tmp);
        hm.cpu_center_x = anchor[0];
        hm.cpu_center_y = anchor[1];
        hm.cpu_valid = true;

        // Auto-bake a 256x256 downhill valley flowmap (R/G=flow dir, B=rapids speed) from baked heightmap (<5ms)
        constexpr int kFlowSz = 256;
        constexpr int kStep = GlbHeightmapState::kSize / kFlowSz; // 4
        std::vector<uint8_t> flow_rgb(static_cast<size_t>(kFlowSz) * kFlowSz * 3, 128);
        auto sampleH = [&](int hx, int hy) -> float {
            hx = std::clamp(hx, 0, GlbHeightmapState::kSize - 1);
            hy = std::clamp(hy, 0, GlbHeightmapState::kSize - 1);
            return hm.cpu_heights[static_cast<size_t>(hy) * GlbHeightmapState::kSize + hx];
        };
        for (int fy = 0; fy < kFlowSz; ++fy) {
            const int cy = fy * kStep + kStep / 2;
            for (int fx = 0; fx < kFlowSz; ++fx) {
                const int cx = fx * kStep + kStep / 2;
                const float hc = sampleH(cx, cy);
                const size_t idx = (static_cast<size_t>(fy) * kFlowSz + fx) * 3;
                if (hc <= -5000.0f) {
                    flow_rgb[idx + 0] = 128;
                    flow_rgb[idx + 1] = 128;
                    flow_rgb[idx + 2] = 0;
                    continue;
                }
                const int rad = 10; // ~5m neighborhood for smooth valley channel direction
                const float hx1 = sampleH(cx + rad, cy);
                const float hx0 = sampleH(cx - rad, cy);
                const float hy1 = sampleH(cx, cy + rad);
                const float hy0 = sampleH(cx, cy - rad);
                float vx = (hx1 > -5000.0f && hx0 > -5000.0f) ? -(hx1 - hx0) : 0.0f;
                float vy = (hy1 > -5000.0f && hy0 > -5000.0f) ? -(hy1 - hy0) : 0.0f;
                float mag = std::sqrt(vx * vx + vy * vy);
                if (mag > 0.05f) {
                    vx /= mag;
                    vy /= mag;
                    float spd = std::clamp(mag * 0.14f, 0.0f, 1.0f);
                    flow_rgb[idx + 0] = static_cast<uint8_t>(std::clamp(0.5f + 0.5f * vx, 0.0f, 1.0f) * 255.0f);
                    flow_rgb[idx + 1] = static_cast<uint8_t>(std::clamp(0.5f + 0.5f * vy, 0.0f, 1.0f) * 255.0f);
                    flow_rgb[idx + 2] = static_cast<uint8_t>(spd * 255.0f);
                } else {
                    flow_rgb[idx + 0] = 128;
                    flow_rgb[idx + 1] = 128;
                    flow_rgb[idx + 2] = 0;
                }
            }
        }
        if (!hm.auto_flow_tex) {
            glGenTextures(1, &hm.auto_flow_tex);
        }
        glBindTexture(GL_TEXTURE_2D, hm.auto_flow_tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, kFlowSz, kFlowSz, 0, GL_RGB, GL_UNSIGNED_BYTE, flow_rgb.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        setAutoWaterFlowmap(hm.auto_flow_tex);
    }

    glClearColor(prev_clear[0], prev_clear[1], prev_clear[2], prev_clear[3]);
    glDepthMask(prev_depth_mask);
    glDepthFunc(static_cast<GLenum>(prev_depth_func));
    if (!prev_depth) glDisable(GL_DEPTH_TEST);
    if (prev_cull) glEnable(GL_CULL_FACE);
    if (prev_blend) glEnable(GL_BLEND);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_tex0));
    glActiveTexture(static_cast<GLenum>(prev_active));
    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glUseProgram(static_cast<GLuint>(prev_prog));
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));
    glViewport(prev_vp[0], prev_vp[1], prev_vp[2], prev_vp[3]);

    hm.baked_hash = scene_hash;
    setGlbHeightmapForWater(hm.height_tex, anchor[0], anchor[1], GlbHeightmapState::kHalfExtent);
}

namespace {

// AAA Ghost-of-Tsushima / BOTW style GPU 3D Cubic Bezier Curved Grass + Terrain Albedo Blending + 3D Solid Wildflowers
struct DynamicGrassState {
    static constexpr int kGridN = 224;         // 224x224 across 280m x 280m (140m radius, ultra-lush up to 2.0 density!)
    static constexpr int kFlowerGridN = 104;   // 104x104 across 224m x 224m (112m radius) for 3D solid wildflowers
    static constexpr int kMaxCutouts = 64;

    // Pass 1: GPU 3D Cubic Bezier Curved Solid Grass Blades (zero alpha-card overdraw!)
    GLuint program = 0;
    GLuint vao = 0;
    GLuint vbo = 0;
    GLuint ebo = 0;
    GLsizei index_count = 0;

    // Pass 2: 3D Solid Wildflower Stems + Multi-Petal Blossoms
    GLuint flower_prog = 0;
    GLuint flower_vao = 0;
    GLuint flower_vbo = 0;
    GLuint flower_ebo = 0;
    GLsizei flower_index_count = 0;

    bool attempted = false;

    struct Uniforms {
        GLint u_vp = -1;
        GLint u_time = -1;
        GLint u_cam_pos = -1;
        GLint u_glb_height = -1;
        GLint u_glb_albedo = -1;
        GLint u_glb_bounds = -1;
        GLint u_water_z = -1;
        GLint u_anchor_z = -1;
        GLint u_density = -1;
        GLint u_height = -1;
        GLint u_sway = -1;
        GLint u_max_elev = -1;
        GLint u_flower_ratio = -1;
        GLint u_grass_seed = -1;
        GLint u_season_mode = -1;
        GLint u_season_strength = -1;
        GLint u_sun_dir = -1;
        GLint u_cutout_count = -1;
        GLint u_cutout_xy_yaw = -1;
        GLint u_cutout_half = -1;
        GLint u_light_count = -1;
        GLint u_light_pos_rad = -1;
        GLint u_light_col_fall = -1;
    };
    Uniforms grass_u;
    Uniforms flower_u;

    std::mutex mtx;
    float density = 0.55f;      // 0.0 .. 1.0 (0 = off)
    float height_m = 0.52f;     // 0.15 .. 1.20 m
    float sway = 0.80f;         // follows Wind tab
    float max_elev_m = 0.0f;    // -5.0 .. 30.0 m relative to default base/water Z: nothing grows below this height!
    float flower_ratio = 0.38f; // 0.0 .. 1.0 wildflower meadow coverage
    int grass_seed = 1;         // gacha reshuffle seed
    std::vector<GrassCutoutObb> cutouts;
};

DynamicGrassState& grassState() {
    static DynamicGrassState gs;
    return gs;
}

static const char* kDynamicGrassVS = R"GLSL(
#version 330 core
layout(location = 0) in vec4 a_blade0; // (ox, oy, blade_yaw, h_mul)
layout(location = 1) in vec4 a_blade1; // (t, side[-1..1], half_width, lean)

uniform mat4 u_vp;
uniform float u_time;
uniform vec3 u_cam_pos;
uniform sampler2D u_glb_height;
uniform vec3 u_glb_bounds; // (center_x, center_y, half_extent)
uniform float u_water_z;
uniform float u_anchor_z;
uniform float u_density;
uniform float u_height;
uniform float u_sway;
uniform float u_max_elev;
uniform float u_grass_seed;
uniform int u_cutout_count;
uniform vec4 u_cutout_xy_yaw[64]; // (cx, cy, cos(-yaw), sin(-yaw))
uniform vec2 u_cutout_half[64];   // (hx, hy)

out float v_t;
out float v_side;
out float v_rand;
out float v_wind_wave;
out vec2 v_huv;
out vec3 v_normal;
out vec3 v_world_pos;

float hash21g(vec2 p) {
    p = fract(p * vec2(127.1, 311.7));
    p += dot(p, p + 34.23);
    return fract(p.x * p.y);
}

float vnoise2g(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash21g(i);
    float b = hash21g(i + vec2(1.0, 0.0));
    float c = hash21g(i + vec2(0.0, 1.0));
    float d = hash21g(i + vec2(1.0, 1.0));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

float fbm2g(vec2 p) {
    float v = 0.0;
    v += 0.55 * vnoise2g(p);
    v += 0.30 * vnoise2g(p * 2.13 + vec2(7.3, 13.7));
    v += 0.15 * vnoise2g(p * 4.41 + vec2(19.1, 5.9));
    return v;
}

void main() {
    const int kN = 224;
    const float kCell = 1.25;
    int ix = gl_InstanceID % kN;
    int iy = gl_InstanceID / kN;

    vec2 cam_snap = floor(u_cam_pos.xy / kCell) * kCell;
    vec2 cell_xy = cam_snap + vec2(float(ix - kN / 2), float(iy - kN / 2)) * kCell;
    vec2 seed_off = vec2(u_grass_seed * 13.7, u_grass_seed * 29.3);

    float r0 = hash21g(cell_xy + seed_off);
    float r1 = hash21g(cell_xy + seed_off + vec2(19.37, 73.11));
    float r2 = hash21g(cell_xy + seed_off + vec2(51.83, 11.29));
    float r3 = hash21g(cell_xy + seed_off + vec2(83.17, 41.63));

    vec2 wxy = cell_xy + (vec2(r1, r2) - 0.5) * (kCell * 0.96);
    float dist_cam = length(wxy - u_cam_pos.xy);
    float dist_density = 1.0 - smoothstep(65.0, 136.0, dist_cam);
    float dist_fade = 1.0 - smoothstep(102.0, 138.0, dist_cam);
    if (dist_density <= 0.01 || dist_fade <= 0.01) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    // Natural organic meadow clumping + gacha density
    float clump = fbm2g(wxy * 0.075 + seed_off * 0.03);
    float clump_mod = smoothstep(0.18, 0.78, clump);
    float base_prob = clamp(u_density * mix(0.24, 1.38, clump_mod) * dist_density, 0.0, 1.0);
    if (r0 > base_prob) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    vec2 huv = (wxy - u_glb_bounds.xy) / (u_glb_bounds.z * 2.0) + vec2(0.5);
    if (huv.x <= 0.01 || huv.x >= 0.99 || huv.y <= 0.01 || huv.y >= 0.99) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }
    float gz = texture(u_glb_height, huv).r;
    if (gz < -1e4) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    // Never grow underwater or on wet splash shoreline
    if (u_water_z > -1e4 && gz < u_water_z + 0.25) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    // Dense on flat ground, gradually sparser uphill until zero at u_max_elev
    float base_z = (u_water_z > -1e4) ? u_water_z : u_anchor_z;
    float elev = gz - base_z;
    float floor_cut = smoothstep(u_max_elev - 0.25, u_max_elev + 0.45, elev);
    float ceil_fade = 1.0 - smoothstep(u_max_elev + 6.0, u_max_elev + 16.0, elev);
    float elev_density = floor_cut * ceil_fade;
    if (elev_density <= 0.01) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    // 4-tap finite difference for terrain normal & slope density
    float texel_step = 1.0 / max(u_glb_bounds.z * 2.0, 1.0);
    float hx0 = texture(u_glb_height, huv - vec2(texel_step, 0.0)).r;
    float hx1 = texture(u_glb_height, huv + vec2(texel_step, 0.0)).r;
    float hy0 = texture(u_glb_height, huv - vec2(0.0, texel_step)).r;
    float hy1 = texture(u_glb_height, huv + vec2(0.0, texel_step)).r;
    if (hx0 < -1e4 || hx1 < -1e4 || hy0 < -1e4 || hy1 < -1e4) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }
    vec2 dz = vec2(hx1 - hx0, hy1 - hy0) * 0.5;
    float grad = length(dz);
    float slope_density = 1.0 - smoothstep(0.18, 0.46, grad);
    if (r0 > base_prob * elev_density * slope_density) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }
    vec3 terrain_n = normalize(vec3(-dz.x, -dz.y, 1.0));

    // Automatic SL & GLB house / building OBB cutout
    for (int i = 0; i < u_cutout_count; ++i) {
        vec4 c = u_cutout_xy_yaw[i];
        vec2 d = wxy - c.xy;
        vec2 local_d = vec2(d.x * c.z - d.y * c.w, d.x * c.w + d.y * c.z);
        if (abs(local_d.x) < u_cutout_half[i].x && abs(local_d.y) < u_cutout_half[i].y) {
            gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
            return;
        }
    }

    // Per-tuft orientation + height & width variation
    float tuft_yaw = r1 * 6.2831853;
    float ct = cos(tuft_yaw), st = sin(tuft_yaw);
    vec2 blade_off = vec2(a_blade0.x * ct - a_blade0.y * st, a_blade0.x * st + a_blade0.y * ct);
    vec2 blade_root_xy = wxy + blade_off * (0.85 + r3 * 0.45);

    float blade_yaw = tuft_yaw + a_blade0.z + (r2 - 0.5) * 0.45;
    vec2 fwd2 = vec2(cos(blade_yaw), sin(blade_yaw));
    vec2 side2 = vec2(-fwd2.y, fwd2.x);

    float elev_fade = mix(0.68, 1.0, elev_density);
    float slope_fade = mix(0.74, 1.0, slope_density);
    float H = u_height * a_blade0.w * (0.68 + r2 * 0.64) * mix(0.85, 1.18, clump_mod) * dist_fade * elev_fade * slope_fade;
    float t = a_blade1.x;
    float side = a_blade1.y;
    float extra_lush = clamp(u_density - 1.0, 0.0, 1.0);
    float half_w = a_blade1.z * (0.95 + r3 * 0.36) * mix(1.0, 1.55, extra_lush) * mix(1.0, 1.90, clamp(dist_cam / 95.0, 0.0, 1.0));
    float lean = a_blade1.w * (0.75 + r1 * 0.55);

    // Traveling Wind Waves (Ghost of Tsushima style sweeping gusts across the meadow)
    vec2 wind_dir = normalize(vec2(0.82, 0.57));
    float wave_phase = dot(blade_root_xy, wind_dir) * 0.14 - u_time * (1.35 + 0.85 * u_sway);
    float gust_wave = 0.5 + 0.5 * sin(wave_phase) * 0.72 + 0.28 * sin(wave_phase * 2.17 + 1.3);
    float micro_flutter = sin(dot(blade_root_xy, vec2(-0.45, 0.89)) * 0.42 - u_time * (2.4 + u_sway) + r2 * 6.28);
    float wind_strength = (gust_wave * 0.85 + micro_flutter * 0.20) * u_sway * 0.42 * H;

    // Cubic Bezier control points in world-relative offsets
    vec3 P0 = vec3(0.0, 0.0, 0.0);
    vec3 P1 = vec3(fwd2 * (lean * 0.18 * H), 0.38 * H);
    vec3 P2 = vec3(fwd2 * (lean * 0.62 * H) + wind_dir * (wind_strength * 0.42), 0.78 * H - abs(wind_strength) * 0.10);
    vec3 P3 = vec3(fwd2 * (lean * 1.04 * H) + wind_dir * wind_strength, max(0.25 * H, 0.96 * H - abs(wind_strength) * 0.26));

    float u = 1.0 - t;
    vec3 curve_pos = (u * u * u) * P0
                   + (3.0 * u * u * t) * P1
                   + (3.0 * u * t * t) * P2
                   + (t * t * t) * P3;
    vec3 curve_tan = normalize(
                     (3.0 * u * u) * (P1 - P0)
                   + (6.0 * u * t) * (P2 - P1)
                   + (3.0 * t * t) * (P3 - P2)
                   + vec3(0.0, 0.0, 1e-4));

    vec3 center_wp = vec3(blade_root_xy.x, blade_root_xy.y, gz - 0.035) + curve_pos;

    // Taper blade width smoothly to a fine pointed tip
    float w = half_w * (1.0 - pow(t, 1.45));

    // View-Space Fattening: subtly widen grazing-angle blades so grass never thins into harsh spikes
    vec3 view_dir = normalize(u_cam_pos - center_wp);
    vec3 side_vec = vec3(side2.x, side2.y, 0.0);
    vec3 cam_right = normalize(cross(view_dir, vec3(0.0, 0.0, 1.0)) + vec3(1e-4, 0.0, 0.0));
    float edge_on = abs(dot(side_vec, view_dir));
    float fatten = smoothstep(0.35, 0.95, edge_on) * w * 0.55;

    // Subtle central V-crease thickness gives each blade true 3D shading
    vec3 blade_face_n = normalize(cross(side_vec, curve_tan));
    if (dot(blade_face_n, view_dir) < 0.0) {
        blade_face_n = -blade_face_n;
    }
    vec3 wp = center_wp
            + side_vec * (side * w)
            + cam_right * (side * fatten)
            + blade_face_n * ((1.0 - abs(side)) * w * 0.22);

    // Normal Blending: blend creased blade normal 65% toward terrain surface normal -> velvety soft shading!
    vec3 creased_n = normalize(blade_face_n + side_vec * (side * 0.35));
    vec3 final_n = normalize(mix(creased_n, terrain_n, 0.65));

    v_t = t;
    v_side = side;
    v_rand = r2;
    v_wind_wave = gust_wave;
    v_huv = huv;
    v_normal = final_n;
    v_world_pos = wp;
    gl_Position = u_vp * vec4(wp, 1.0);
}
)GLSL";

static const char* kDynamicGrassFS = R"GLSL(
#version 330 core
in float v_t;
in float v_side;
in float v_rand;
in float v_wind_wave;
in vec2 v_huv;
in vec3 v_normal;
in vec3 v_world_pos;

uniform sampler2D u_glb_albedo;
uniform vec3 u_cam_pos;
uniform vec3 u_sun_dir;
uniform int u_season_mode;
uniform float u_season_strength;
uniform int u_light_count;
uniform vec4 u_light_pos_rad[16];
uniform vec4 u_light_col_fall[16];
uniform int u_roof_count;
uniform vec4 u_roof_xy_yaw[32]; // (cx, cy, cos(-yaw), sin(-yaw))
uniform vec3 u_roof_half_z[32]; // (hx, hy, top_z)

out vec4 FragColor;

void main() {
    // 1. Sample underlying baked terrain albedo (decoded to linear space) for seamless root blending
    vec3 ground_srgb = texture(u_glb_albedo, v_huv).rgb;
    vec3 ground_lin = pow(max(ground_srgb, vec3(0.01)), vec3(2.2));

    // 2. Rich seasonal blade color gradient (base -> lush mid -> sunlit tip)
    vec3 base_col = vec3(0.055, 0.145, 0.028);
    vec3 tip_col  = vec3(0.245, 0.440, 0.072);

    float s_str = clamp(u_season_strength, 0.0, 1.0);
    vec3 s_base = base_col;
    vec3 s_tip  = tip_col;
    if (u_season_mode == 0) {
        // Spring: fresh tender lime-emerald
        s_base = vec3(0.060, 0.165, 0.030);
        s_tip  = vec3(0.295, 0.510, 0.082);
    } else if (u_season_mode == 1) {
        // Summer: deep velvety meadow green
        s_base = vec3(0.038, 0.125, 0.025);
        s_tip  = vec3(0.185, 0.375, 0.062);
    } else if (u_season_mode == 2) {
        // Autumn: warm golden-ochre, honey-wheat & russet tips (varied per tuft!)
        vec3 gold_tip = vec3(0.540, 0.340, 0.058);
        vec3 rust_tip = vec3(0.450, 0.195, 0.042);
        vec3 olive_tip = vec3(0.320, 0.310, 0.065);
        s_base = vec3(0.110, 0.082, 0.026);
        s_tip  = (v_rand < 0.35) ? olive_tip : ((v_rand < 0.78) ? gold_tip : rust_tip);
    } else {
        // Winter: pale dry straw + soft calm matte snow tips (zero glare)
        s_base = vec3(0.105, 0.095, 0.068);
        s_tip  = mix(vec3(0.200, 0.185, 0.145), vec3(0.240, 0.270, 0.310), smoothstep(0.35, 0.95, v_t) * 0.78);
    }
    base_col = mix(base_col, s_base, s_str);
    tip_col  = mix(tip_col, s_tip, s_str);

    // Subtle per-tuft hue/brightness variance + central spine vein highlight
    float tuft_var = 0.82 + v_rand * 0.38;
    float spine = 1.0 + (1.0 - abs(v_side)) * 0.10;
    vec3 blade_col = mix(base_col, tip_col, pow(clamp(v_t, 0.0, 1.0), 0.78)) * tuft_var * spine;

    // 3. Terrain Albedo Color Blending (lower 50% of blade melts seamlessly into ground color!)
    // Slightly brighten ground_lin in winter or preserve organic meadow transition
    vec3 col = mix(ground_lin * 0.92, blade_col, smoothstep(0.0, 0.58, v_t));

    // 4. Lighting: Day/Night smooth transition + Soft Wrap Diffuse + Fake SSS + 16 SL Point Lights
    vec3 N = normalize(v_normal);
    vec3 L = normalize(u_sun_dir);
    vec3 V = normalize(u_cam_pos - v_world_pos);
    float day_factor = smoothstep(-0.14, 0.18, L.z);
    float sun_elev = clamp(L.z * 1.15 + 0.15, 0.0, 1.0) * day_factor;

    float ndl = clamp(dot(N, L) * 0.65 + 0.35, 0.0, 1.0) * day_factor;
    vec3 sky_amb = mix(vec3(0.032, 0.045, 0.082), mix(vec3(0.24, 0.29, 0.34), vec3(0.42, 0.48, 0.56), sun_elev), day_factor);
    vec3 sun_col = mix(vec3(1.05, 0.72, 0.45), vec3(1.18, 1.12, 0.98), clamp(L.z * 2.2, 0.0, 1.0));
    vec3 moon_lit = vec3(0.085, 0.115, 0.185) * (1.0 - day_factor);

    vec3 pt_light = vec3(0.0);
    for (int li = 0; li < u_light_count && li < 16; ++li) {
        vec3 to_l = u_light_pos_rad[li].xyz - v_world_pos;
        float rad = max(u_light_pos_rad[li].w, 0.1);
        float dist = length(to_l);
        if (dist < rad) {
            float att = pow(clamp(1.0 - dist / rad, 0.0, 1.0), clamp(u_light_col_fall[li].w, 0.5, 3.0));
            pt_light += u_light_col_fall[li].rgb * att * 1.35;
        }
    }

    // Fake Subsurface Scattering (SSS): warm translucent glow when looking toward the sun!
    float back_lit = pow(clamp(dot(V, -L), 0.0, 1.0), 3.0);
    float sss_mask = smoothstep(0.18, 1.0, v_t) * sun_elev;
    vec3 sss_col = tip_col * vec3(1.45, 1.35, 0.75);
    vec3 sss = sss_col * back_lit * sss_mask * 0.72;

    // Subtle traveling wind-wave sunlit shimmer across upper meadow tips
    float wave_shimmer = 1.0 + (v_wind_wave - 0.5) * 0.18 * v_t;

    // Soft root ambient occlusion
    float ao = mix(0.56, 1.08, pow(clamp(v_t, 0.0, 1.0), 0.65));

    float day_boost = 1.0 + 0.10 * smoothstep(0.14, 0.26, L.z);
    vec3 lit = col * (sky_amb * 0.44 + sun_col * ndl * 0.88 + moon_lit + pt_light) * ao * wave_shimmer * day_boost + sss;
    FragColor = vec4(lit, 1.0);
}
)GLSL";

// Pass 2: 3D Solid Wildflower Stems + Multi-Petal Blossoms (sunflowers, white daisies, lavender)
static const char* kDynamicFlowerVS = R"GLSL(
#version 330 core
layout(location = 0) in vec3 a_pos;   // local 3D flower stem/blossom vertex (z in 0..1)
layout(location = 1) in vec3 a_nor;   // local vertex normal
layout(location = 2) in float a_part; // 0.0 = green stem/leaf, 1.0 = flower center disk, 2.0 = petals

uniform mat4 u_vp;
uniform float u_time;
uniform vec3 u_cam_pos;
uniform sampler2D u_glb_height;
uniform vec3 u_glb_bounds;
uniform float u_water_z;
uniform float u_anchor_z;
uniform float u_density;
uniform float u_height;
uniform float u_sway;
uniform float u_max_elev;
uniform float u_flower_ratio;
uniform float u_grass_seed;
uniform int u_season_mode;
uniform int u_cutout_count;
uniform vec4 u_cutout_xy_yaw[64];
uniform vec2 u_cutout_half[64];

out float v_part;
out float v_variant;
out float v_t;
out vec3 v_normal;
out vec3 v_world_pos;

float hash21f(vec2 p) {
    p = fract(p * vec2(127.1, 311.7));
    p += dot(p, p + 34.23);
    return fract(p.x * p.y);
}

float vnoise2f(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash21f(i);
    float b = hash21f(i + vec2(1.0, 0.0));
    float c = hash21f(i + vec2(0.0, 1.0));
    float d = hash21f(i + vec2(1.0, 1.0));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

float fbm2f(vec2 p) {
    float v = 0.0;
    v += 0.55 * vnoise2f(p);
    v += 0.30 * vnoise2f(p * 2.13 + vec2(7.3, 13.7));
    v += 0.15 * vnoise2f(p * 4.41 + vec2(19.1, 5.9));
    return v;
}

void main() {
    const int kN = 104;
    const float kCell = 2.15;
    int ix = gl_InstanceID % kN;
    int iy = gl_InstanceID / kN;

    vec2 cam_snap = floor(u_cam_pos.xy / kCell) * kCell;
    vec2 cell_xy = cam_snap + vec2(float(ix - kN / 2), float(iy - kN / 2)) * kCell;
    vec2 seed_off = vec2(u_grass_seed * 17.3 + 5.1, u_grass_seed * 31.7 + 9.4);

    float r0 = hash21f(cell_xy + seed_off);
    float r1 = hash21f(cell_xy + seed_off + vec2(23.1, 67.4));
    float r2 = hash21f(cell_xy + seed_off + vec2(57.9, 13.8));
    float r3 = hash21f(cell_xy + seed_off + vec2(91.2, 39.5));

    vec2 wxy = cell_xy + (vec2(r1, r2) - 0.5) * (kCell * 0.94);
    float dist_cam = length(wxy - u_cam_pos.xy);
    float dist_density = 1.0 - smoothstep(45.0, 110.0, dist_cam);
    float dist_fade = 1.0 - smoothstep(82.0, 112.0, dist_cam);
    if (dist_density <= 0.01 || dist_fade <= 0.01 || u_season_mode == 3) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    // Cohesive sunlit wildflower meadow patches (fewer in autumn, sleeping in winter)
    float patch_n = fbm2f(wxy * 0.12 + vec2(43.2, 91.7) + seed_off * 0.04);
    float season_mul = (u_season_mode == 2) ? 0.38 : 1.0;
    float prob = clamp(u_flower_ratio * clamp(u_density * 1.45, 0.25, 1.0) * season_mul * smoothstep(0.28, 0.72, patch_n) * 1.45 * dist_density, 0.0, 0.94);
    if (r0 > prob) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    vec2 huv = (wxy - u_glb_bounds.xy) / (u_glb_bounds.z * 2.0) + vec2(0.5);
    if (huv.x <= 0.01 || huv.x >= 0.99 || huv.y <= 0.01 || huv.y >= 0.99) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }
    float gz = texture(u_glb_height, huv).r;
    if (gz < -1e4 || (u_water_z > -1e4 && gz < u_water_z + 0.30)) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    float base_z = (u_water_z > -1e4) ? u_water_z : u_anchor_z;
    float elev = gz - base_z;
    float floor_cut = smoothstep(u_max_elev - 0.25, u_max_elev + 0.45, elev);
    float ceil_fade = 1.0 - smoothstep(u_max_elev + 6.0, u_max_elev + 16.0, elev);
    float elev_density = floor_cut * ceil_fade;
    if (elev_density <= 0.01) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    float texel_step = 1.0 / max(u_glb_bounds.z * 2.0, 1.0);
    float hx0 = texture(u_glb_height, huv - vec2(texel_step, 0.0)).r;
    float hx1 = texture(u_glb_height, huv + vec2(texel_step, 0.0)).r;
    float hy0 = texture(u_glb_height, huv - vec2(0.0, texel_step)).r;
    float hy1 = texture(u_glb_height, huv + vec2(0.0, texel_step)).r;
    if (hx0 < -1e4 || hx1 < -1e4 || hy0 < -1e4 || hy1 < -1e4) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }
    float grad = length(vec2(hx1 - hx0, hy1 - hy0)) * 0.5;
    float slope_density = 1.0 - smoothstep(0.18, 0.44, grad);
    if (r0 > prob * elev_density * slope_density) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    for (int i = 0; i < u_cutout_count; ++i) {
        vec4 c = u_cutout_xy_yaw[i];
        vec2 d = wxy - c.xy;
        vec2 local_d = vec2(d.x * c.z - d.y * c.w, d.x * c.w + d.y * c.z);
        if (abs(local_d.x) < u_cutout_half[i].x && abs(local_d.y) < u_cutout_half[i].y) {
            gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
            return;
        }
    }

    float yaw = r1 * 6.2831853;
    float cy = cos(yaw), sy = sin(yaw);
    float flower_h_base = min(u_height, 1.05);
    float H = flower_h_base * (0.85 + r2 * 0.55) * dist_fade * mix(0.75, 1.0, elev_density);
    float S = (0.78 + r3 * 0.48) * mix(0.85, 1.15, clamp(flower_h_base / 0.55, 0.5, 1.2));

    vec3 lp = vec3(a_pos.x * S, a_pos.y * S, a_pos.z * H);
    vec3 rot_p = vec3(lp.x * cy - lp.y * sy, lp.x * sy + lp.y * cy, lp.z);
    vec3 rot_n = normalize(vec3(a_nor.x * cy - a_nor.y * sy, a_nor.x * sy + a_nor.y * cy, a_nor.z));

    // Synchronized traveling wind wave with grass blades
    vec2 wind_dir = normalize(vec2(0.82, 0.57));
    float wave_phase = dot(wxy, wind_dir) * 0.14 - u_time * (1.35 + 0.85 * u_sway);
    float gust_wave = 0.5 + 0.5 * sin(wave_phase) * 0.72 + 0.28 * sin(wave_phase * 2.17 + 1.3);
    float t = clamp(a_pos.z, 0.0, 1.0);
    float bend = (t * t) * gust_wave * u_sway * 0.34 * H;
    rot_p.xy += wind_dir * bend;
    rot_p.z  -= abs(bend) * 0.22;

    vec3 wp = vec3(wxy.x + rot_p.x, wxy.y + rot_p.y, gz + rot_p.z - 0.03);
    v_part = a_part;
    v_variant = r3;
    v_t = t;
    v_normal = rot_n;
    v_world_pos = wp;
    gl_Position = u_vp * vec4(wp, 1.0);
}
)GLSL";

static const char* kDynamicFlowerFS = R"GLSL(
#version 330 core
in float v_part;
in float v_variant;
in float v_t;
in vec3 v_normal;
in vec3 v_world_pos;

uniform vec3 u_cam_pos;
uniform vec3 u_sun_dir;
uniform int u_light_count;
uniform vec4 u_light_pos_rad[16];
uniform vec4 u_light_col_fall[16];
uniform int u_roof_count;
uniform vec4 u_roof_xy_yaw[32]; // (cx, cy, cos(-yaw), sin(-yaw))
uniform vec3 u_roof_half_z[32]; // (hx, hy, top_z)

out vec4 FragColor;

void main() {
    vec3 col;
    if (v_part < 0.5) {
        // Lush green flower stem
        col = mix(vec3(0.055, 0.145, 0.030), vec3(0.140, 0.305, 0.052), v_t);
    } else if (v_part < 1.5) {
        // Center disk: rich dark-chocolate brown for golden sunflowers, golden yellow for white/lavender daisies
        col = (v_variant < 0.68) ? vec3(0.085, 0.042, 0.012) : vec3(0.760, 0.540, 0.045);
    } else {
        // Vivid petals: 68% golden mini-sunflowers, 20% crisp white meadow daisies, 12% soft lavender blossoms
        if (v_variant < 0.68) {
            col = vec3(0.920, 0.660, 0.045);
        } else if (v_variant < 0.88) {
            col = vec3(0.880, 0.890, 0.840);
        } else {
            col = vec3(0.680, 0.380, 0.780);
        }
    }

    vec3 N = normalize(v_normal);
    vec3 L = normalize(u_sun_dir);
    vec3 V = normalize(u_cam_pos - v_world_pos);
    float day_factor = smoothstep(-0.14, 0.18, L.z);
    float ndl = clamp(dot(N, L) * 0.60 + 0.40, 0.0, 1.0) * day_factor;
    float back_lit = pow(clamp(dot(V, -L), 0.0, 1.0), 2.5) * ((v_part > 1.5) ? 0.45 : 0.15) * day_factor;
    vec3 pt_light = vec3(0.0);
    for (int li = 0; li < u_light_count && li < 16; ++li) {
        vec3 to_l = u_light_pos_rad[li].xyz - v_world_pos;
        float rad = max(u_light_pos_rad[li].w, 0.1);
        float dist = length(to_l);
        if (dist < rad) {
            float att = pow(clamp(1.0 - dist / rad, 0.0, 1.0), clamp(u_light_col_fall[li].w, 0.5, 3.0));
            pt_light += u_light_col_fall[li].rgb * att * 1.35;
        }
    }
    float ao = mix(0.62, 1.05, v_t);
    vec3 env_light = mix(vec3(0.06, 0.08, 0.14), vec3(0.42 + 0.86 * ndl), day_factor);
    vec3 lit = col * (env_light + pt_light) * ao + col * back_lit;
    FragColor = vec4(lit, 1.0);
}
)GLSL";

static void queryGrassUniforms(GLuint prog, DynamicGrassState::Uniforms& u) {
    u.u_vp              = glGetUniformLocation(prog, "u_vp");
    u.u_time            = glGetUniformLocation(prog, "u_time");
    u.u_cam_pos         = glGetUniformLocation(prog, "u_cam_pos");
    u.u_glb_height      = glGetUniformLocation(prog, "u_glb_height");
    u.u_glb_albedo      = glGetUniformLocation(prog, "u_glb_albedo");
    u.u_glb_bounds      = glGetUniformLocation(prog, "u_glb_bounds");
    u.u_water_z         = glGetUniformLocation(prog, "u_water_z");
    u.u_anchor_z        = glGetUniformLocation(prog, "u_anchor_z");
    u.u_density         = glGetUniformLocation(prog, "u_density");
    u.u_height          = glGetUniformLocation(prog, "u_height");
    u.u_sway            = glGetUniformLocation(prog, "u_sway");
    u.u_max_elev        = glGetUniformLocation(prog, "u_max_elev");
    u.u_flower_ratio    = glGetUniformLocation(prog, "u_flower_ratio");
    u.u_grass_seed      = glGetUniformLocation(prog, "u_grass_seed");
    u.u_season_mode     = glGetUniformLocation(prog, "u_season_mode");
    u.u_season_strength = glGetUniformLocation(prog, "u_season_strength");
    u.u_sun_dir         = glGetUniformLocation(prog, "u_sun_dir");
    u.u_cutout_count    = glGetUniformLocation(prog, "u_cutout_count");
    u.u_cutout_xy_yaw   = glGetUniformLocation(prog, "u_cutout_xy_yaw");
    u.u_cutout_half     = glGetUniformLocation(prog, "u_cutout_half");
    u.u_light_count     = glGetUniformLocation(prog, "u_light_count");
    u.u_light_pos_rad   = glGetUniformLocation(prog, "u_light_pos_rad");
    u.u_light_col_fall  = glGetUniformLocation(prog, "u_light_col_fall");
}

bool ensureDynamicGrassResources() {
    auto& gs = grassState();
    if (gs.program && gs.vao && gs.flower_prog && gs.flower_vao) return true;
    if (gs.attempted) return false;
    gs.attempted = true;

    auto linkProgram = [](const char* vs_src, const char* fs_src) -> GLuint {
        GLuint vs = compileStage(GL_VERTEX_SHADER, vs_src);
        GLuint fs = compileStage(GL_FRAGMENT_SHADER, fs_src);
        if (!vs || !fs) {
            if (vs) glDeleteShader(vs);
            if (fs) glDeleteShader(fs);
            return 0;
        }
        GLuint prog = glCreateProgram();
        glAttachShader(prog, vs);
        glAttachShader(prog, fs);
        glLinkProgram(prog);
        glDeleteShader(vs);
        glDeleteShader(fs);
        GLint ok = GL_FALSE;
        glGetProgramiv(prog, GL_LINK_STATUS, &ok);
        if (!ok) {
            glDeleteProgram(prog);
            return 0;
        }
        return prog;
    };

    gs.program = linkProgram(kDynamicGrassVS, kDynamicGrassFS);
    gs.flower_prog = linkProgram(kDynamicFlowerVS, kDynamicFlowerFS);
    if (!gs.program || !gs.flower_prog) {
        return false;
    }
    queryGrassUniforms(gs.program, gs.grass_u);
    queryGrassUniforms(gs.flower_prog, gs.flower_u);

    GLint prev_vao = 0, prev_ab = 0, prev_eb = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_ab);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prev_eb);

    // 1. Build 7-blade 3D Cubic Bezier curved grass tuft mesh (5 height segments, 3-wide central V-crease, sharp tip)
    struct BladeVtx {
        float ox, oy, blade_yaw, h_mul;
        float t, side, half_w, lean;
    };
    std::vector<BladeVtx> bverts;
    std::vector<uint32_t> bidx;

    struct BladeSpec { float ox, oy, yaw, h_mul, half_w, lean; };
    const BladeSpec kTuftBlades[7] = {
        { 0.00f,  0.00f, 0.20f, 1.12f, 0.036f, 0.30f },
        { 0.16f,  0.06f, 0.95f, 0.98f, 0.033f, 0.44f },
        {-0.15f,  0.11f, 2.05f, 1.04f, 0.034f, 0.40f },
        {-0.18f, -0.09f, 3.30f, 0.86f, 0.031f, 0.48f },
        { 0.04f, -0.18f, 4.55f, 0.94f, 0.033f, 0.42f },
        { 0.21f, -0.12f, 5.60f, 0.78f, 0.030f, 0.52f },
        {-0.06f,  0.20f, 1.50f, 0.82f, 0.029f, 0.46f },
    };
    const float kTLevels[4] = {0.0f, 0.25f, 0.50f, 0.75f};
    const float kSides[3]   = {-1.0f, 0.0f, 1.0f};
    for (const auto& b : kTuftBlades) {
        const uint32_t base = static_cast<uint32_t>(bverts.size());
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 3; ++col) {
                bverts.push_back({b.ox, b.oy, b.yaw, b.h_mul, kTLevels[row], kSides[col], b.half_w, b.lean});
            }
        }
        // Sharp pointed tip at t = 1.0
        const uint32_t tip = static_cast<uint32_t>(bverts.size());
        bverts.push_back({b.ox, b.oy, b.yaw, b.h_mul, 1.0f, 0.0f, b.half_w, b.lean});

        for (int row = 0; row < 3; ++row) {
            uint32_t r0 = base + row * 3;
            uint32_t r1 = base + (row + 1) * 3;
            // Left half quad
            bidx.push_back(r0 + 0); bidx.push_back(r0 + 1); bidx.push_back(r1 + 0);
            bidx.push_back(r0 + 1); bidx.push_back(r1 + 1); bidx.push_back(r1 + 0);
            // Right half quad
            bidx.push_back(r0 + 1); bidx.push_back(r0 + 2); bidx.push_back(r1 + 1);
            bidx.push_back(r0 + 2); bidx.push_back(r1 + 2); bidx.push_back(r1 + 1);
        }
        // Tip cap (2 triangles converging to tip)
        uint32_t top_row = base + 3 * 3;
        bidx.push_back(top_row + 0); bidx.push_back(top_row + 1); bidx.push_back(tip);
        bidx.push_back(top_row + 1); bidx.push_back(top_row + 2); bidx.push_back(tip);
    }
    gs.index_count = static_cast<GLsizei>(bidx.size());

    glGenVertexArrays(1, &gs.vao);
    glBindVertexArray(gs.vao);
    glGenBuffers(1, &gs.vbo);
    glBindBuffer(GL_ARRAY_BUFFER, gs.vbo);
    glBufferData(GL_ARRAY_BUFFER, bverts.size() * sizeof(BladeVtx), bverts.data(), GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(BladeVtx), (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(BladeVtx), (void*)(4 * sizeof(float)));
    glGenBuffers(1, &gs.ebo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gs.ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, bidx.size() * sizeof(uint32_t), bidx.data(), GL_STATIC_DRAW);

    // 2. Build 3D solid wildflower cluster mesh (3 staggered stems + cup-shaped multi-petal blossom heads)
    struct FlowerVtx { float x, y, z, nx, ny, nz, part; };
    std::vector<FlowerVtx> fverts;
    std::vector<uint32_t> fidx;
    auto addWildflowerStemAndHead = [&](float ox, float oy, float h_mul, float head_rad, float tilt_ang) {
        const float ct = std::cos(tilt_ang), st = std::sin(tilt_ang);
        // Slender crossed stem (4 quads)
        const float sw = 0.014f;
        const float z_top = 0.96f * h_mul;
        for (int p = 0; p < 2; ++p) {
            const float ang = static_cast<float>(p) * 1.5707963f;
            const float ca = std::cos(ang), sa = std::sin(ang);
            const uint32_t base = static_cast<uint32_t>(fverts.size());
            fverts.push_back({ox - sw * ca, oy - sw * sa, 0.0f, -sa, ca, 0.2f, 0.0f});
            fverts.push_back({ox + sw * ca, oy + sw * sa, 0.0f, -sa, ca, 0.2f, 0.0f});
            fverts.push_back({ox + ct * 0.05f - sw * 0.7f * ca, oy + st * 0.05f - sw * 0.7f * sa, z_top, -sa, ca, 0.2f, 0.0f});
            fverts.push_back({ox + ct * 0.05f + sw * 0.7f * ca, oy + st * 0.05f + sw * 0.7f * sa, z_top, -sa, ca, 0.2f, 0.0f});
            fidx.push_back(base + 0); fidx.push_back(base + 1); fidx.push_back(base + 2);
            fidx.push_back(base + 1); fidx.push_back(base + 3); fidx.push_back(base + 2);
        }

        // Slightly tilted 3D blossom head center
        const float hx = ox + ct * 0.05f;
        const float hy = oy + st * 0.05f;
        const float hz = z_top;
        // Tilt basis (normal tilted ~22 deg outward so blossoms face both sky and player)
        const float n_x = ct * 0.36f, n_y = st * 0.36f, n_z = 0.933f;
        const float u_x = -st, u_y = ct, u_z = 0.0f;
        const float v_x = -ct * 0.933f, v_y = -st * 0.933f, v_z = 0.36f;

        // Center disk (8-sided slightly domed disk, part = 1.0)
        const int kSegs = 8;
        const float disk_r = head_rad * 0.36f;
        const uint32_t c_idx = static_cast<uint32_t>(fverts.size());
        fverts.push_back({hx + n_x * 0.018f, hy + n_y * 0.018f, hz + n_z * 0.018f, n_x, n_y, n_z, 1.0f});
        for (int s = 0; s < kSegs; ++s) {
            const float a = static_cast<float>(s) * (6.2831853f / kSegs);
            const float ca = std::cos(a), sa = std::sin(a);
            fverts.push_back({
                hx + (u_x * ca + v_x * sa) * disk_r,
                hy + (u_y * ca + v_y * sa) * disk_r,
                hz + (u_z * ca + v_z * sa) * disk_r,
                n_x, n_y, n_z, 1.0f
            });
        }
        for (int s = 0; s < kSegs; ++s) {
            fidx.push_back(c_idx);
            fidx.push_back(c_idx + 1 + s);
            fidx.push_back(c_idx + 1 + ((s + 1) % kSegs));
        }

        // 10 crisp 3D petals radiating outward with gentle cup lift (part = 2.0)
        const int kPetals = 10;
        for (int p = 0; p < kPetals; ++p) {
            const float a = static_cast<float>(p) * (6.2831853f / kPetals);
            const float ca = std::cos(a), sa = std::sin(a);
            const float p_dir_x = u_x * ca + v_x * sa;
            const float p_dir_y = u_y * ca + v_y * sa;
            const float p_dir_z = u_z * ca + v_z * sa;
            const float p_tan_x = -u_x * sa + v_x * ca;
            const float p_tan_y = -u_y * sa + v_y * ca;
            const float p_tan_z = -u_z * sa + v_z * ca;
            const float pw = head_rad * 0.19f;
            const float r_in = disk_r * 0.85f;
            const float r_mid = head_rad * 0.72f;
            const float r_tip = head_rad * 1.12f;
            const float cup_mid = 0.010f;
            const float cup_tip = 0.004f;
            const uint32_t pb = static_cast<uint32_t>(fverts.size());
            fverts.push_back({hx + p_dir_x * r_in, hy + p_dir_y * r_in, hz + p_dir_z * r_in, n_x, n_y, n_z, 2.0f});
            fverts.push_back({hx + p_dir_x * r_mid - p_tan_x * pw + n_x * cup_mid, hy + p_dir_y * r_mid - p_tan_y * pw + n_y * cup_mid, hz + p_dir_z * r_mid - p_tan_z * pw + n_z * cup_mid, n_x, n_y, n_z, 2.0f});
            fverts.push_back({hx + p_dir_x * r_mid + p_tan_x * pw + n_x * cup_mid, hy + p_dir_y * r_mid + p_tan_y * pw + n_y * cup_mid, hz + p_dir_z * r_mid + p_tan_z * pw + n_z * cup_mid, n_x, n_y, n_z, 2.0f});
            fverts.push_back({hx + p_dir_x * r_tip + n_x * cup_tip, hy + p_dir_y * r_tip + n_y * cup_tip, hz + p_dir_z * r_tip + n_z * cup_tip, n_x, n_y, n_z, 2.0f});
            fidx.push_back(pb + 0); fidx.push_back(pb + 1); fidx.push_back(pb + 2);
            fidx.push_back(pb + 1); fidx.push_back(pb + 3); fidx.push_back(pb + 2);
        }
    };
    addWildflowerStemAndHead( 0.00f,  0.00f, 1.06f, 0.088f, 0.4f);
    addWildflowerStemAndHead( 0.16f,  0.10f, 0.88f, 0.072f, 2.3f);
    addWildflowerStemAndHead(-0.14f,  0.12f, 0.94f, 0.078f, 4.4f);
    gs.flower_index_count = static_cast<GLsizei>(fidx.size());

    glGenVertexArrays(1, &gs.flower_vao);
    glBindVertexArray(gs.flower_vao);
    glGenBuffers(1, &gs.flower_vbo);
    glBindBuffer(GL_ARRAY_BUFFER, gs.flower_vbo);
    glBufferData(GL_ARRAY_BUFFER, fverts.size() * sizeof(FlowerVtx), fverts.data(), GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(FlowerVtx), (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(FlowerVtx), (void*)(3 * sizeof(float)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, sizeof(FlowerVtx), (void*)(6 * sizeof(float)));
    glGenBuffers(1, &gs.flower_ebo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gs.flower_ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, fidx.size() * sizeof(uint32_t), fidx.data(), GL_STATIC_DRAW);

    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prev_ab));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(prev_eb));
    return true;
}

void renderDynamicGrassPass(
    const std::array<float, 3>& camera_pos,
    const std::array<float, 3>& anchor,
    float world_yaw_rad,
    const std::vector<SceneBuilderItem>& items,
    const float vp[16])
{
    auto& gs = grassState();
    auto& hm = glbHeightmapState();
    if (hm.height_tex == 0 || hm.albedo_tex == 0) return;

    float density = 0.0f, height_m = 0.52f, sway = 0.80f, max_elev_m = 10.0f, flower_ratio = 0.38f;
    int grass_seed = 1;
    std::vector<GrassCutoutObb> cutouts;
    {
        std::lock_guard<std::mutex> lk(gs.mtx);
        density = gs.density;
        height_m = gs.height_m;
        sway = gs.sway;
        max_elev_m = gs.max_elev_m;
        flower_ratio = gs.flower_ratio;
        grass_seed = gs.grass_seed;
        cutouts = gs.cutouts;
    }
    if (density <= 0.005f || height_m <= 0.02f) return;
    if (!ensureDynamicGrassResources()) return;

    auto& st = glbState();
    // Append non-terrain, non-plant GLB buildings/houses/piers to cutouts
    const float cos_wy = std::cos(world_yaw_rad);
    const float sin_wy = std::sin(world_yaw_rad);
    for (const auto& item : items) {
        if (cutouts.size() >= DynamicGrassState::kMaxCutouts) break;
        if (item.model_key.empty()) continue;
        auto git = st.gpu_models.find(item.model_key);
        if (git == st.gpu_models.end()) continue;
        if (git->second.is_plant || git->second.has_foliage) continue;
        const float sx = std::fabs((git->second.bbox_max[0] - git->second.bbox_min[0]) * item.scale[0]);
        const float sy = std::fabs((git->second.bbox_max[1] - git->second.bbox_min[1]) * item.scale[1]);
        if (std::max(sx, sy) >= 28.0f || std::max(sx, sy) < 1.5f) continue;
        GrassCutoutObb obb;
        obb.cx = anchor[0] + (item.position[0] * cos_wy - item.position[1] * sin_wy);
        obb.cy = anchor[1] + (item.position[0] * sin_wy + item.position[1] * cos_wy);
        obb.half_x = sx * 0.5f + 0.25f;
        obb.half_y = sy * 0.5f + 0.25f;
        obb.yaw_rad = world_yaw_rad + item.rotation_deg[2] * (3.14159265358979323846f / 180.0f);
        cutouts.push_back(obb);
    }

    int season_mode = 0;
    float season_strength = 1.0f;
    float wind_strength = 0.60f;
    float water_z = -1e5f;
    float sun_dir[3] = {0.45f, 0.35f, 0.82f};
    int light_count = 0;
    float light_pos_rad[GlbRenderState::kMaxPointLights * 4] = {};
    float light_col_fall[GlbRenderState::kMaxPointLights * 4] = {};
    {
        std::lock_guard<std::mutex> lk(st.pending_mtx);
        season_mode = st.season_mode;
        season_strength = st.season_strength;
        wind_strength = st.wind_strength;
        water_z = st.water_level_z;
        sun_dir[0] = st.sun_dir[0];
        sun_dir[1] = st.sun_dir[1];
        sun_dir[2] = st.sun_dir[2];
        light_count = st.point_light_count;
        if (light_count > 0) {
            std::memcpy(light_pos_rad, st.point_light_pos_rad, static_cast<size_t>(light_count) * 4 * sizeof(float));
            std::memcpy(light_col_fall, st.point_light_col_fall, static_cast<size_t>(light_count) * 4 * sizeof(float));
        }
    }
    sway = std::clamp(wind_strength, 0.0f, 3.0f);

    const int n_cut = std::min(static_cast<int>(cutouts.size()), DynamicGrassState::kMaxCutouts);
    float xy_yaw[DynamicGrassState::kMaxCutouts * 4];
    float half_xy[DynamicGrassState::kMaxCutouts * 2];
    for (int i = 0; i < n_cut; ++i) {
        xy_yaw[i * 4 + 0] = cutouts[i].cx;
        xy_yaw[i * 4 + 1] = cutouts[i].cy;
        xy_yaw[i * 4 + 2] = std::cos(-cutouts[i].yaw_rad);
        xy_yaw[i * 4 + 3] = std::sin(-cutouts[i].yaw_rad);
        half_xy[i * 2 + 0] = cutouts[i].half_x;
        half_xy[i * 2 + 1] = cutouts[i].half_y;
    }

    GLint prev_prog = 0, prev_vao = 0, prev_active = 0, prev_tex0 = 0, prev_tex1 = 0;
    GLboolean prev_cull = glIsEnabled(GL_CULL_FACE);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex0);
    glActiveTexture(GL_TEXTURE1);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex1);

    static const auto s_grass_t0 = std::chrono::steady_clock::now();
    const float t_sec = std::chrono::duration<float>(std::chrono::steady_clock::now() - s_grass_t0).count();

    auto bindCommonUniforms = [&](const DynamicGrassState::Uniforms& u) {
        if (u.u_vp >= 0)              glUniformMatrix4fv(u.u_vp, 1, GL_FALSE, vp);
        if (u.u_time >= 0)            glUniform1f(u.u_time, t_sec);
        if (u.u_cam_pos >= 0)         glUniform3f(u.u_cam_pos, camera_pos[0], camera_pos[1], camera_pos[2]);
        if (u.u_glb_bounds >= 0)      glUniform3f(u.u_glb_bounds, anchor[0], anchor[1], GlbHeightmapState::kHalfExtent);
        if (u.u_water_z >= 0)         glUniform1f(u.u_water_z, water_z);
        if (u.u_anchor_z >= 0)        glUniform1f(u.u_anchor_z, anchor[2]);
        if (u.u_density >= 0)         glUniform1f(u.u_density, density);
        if (u.u_height >= 0)          glUniform1f(u.u_height, height_m);
        if (u.u_sway >= 0)            glUniform1f(u.u_sway, sway);
        if (u.u_max_elev >= 0)        glUniform1f(u.u_max_elev, max_elev_m);
        if (u.u_flower_ratio >= 0)    glUniform1f(u.u_flower_ratio, flower_ratio);
        if (u.u_grass_seed >= 0)      glUniform1f(u.u_grass_seed, static_cast<float>(grass_seed));
        if (u.u_season_mode >= 0)     glUniform1i(u.u_season_mode, season_mode);
        if (u.u_season_strength >= 0) glUniform1f(u.u_season_strength, season_strength);
        if (u.u_sun_dir >= 0)         glUniform3fv(u.u_sun_dir, 1, sun_dir);
        if (u.u_cutout_count >= 0)    glUniform1i(u.u_cutout_count, n_cut);
        if (n_cut > 0) {
            if (u.u_cutout_xy_yaw >= 0) glUniform4fv(u.u_cutout_xy_yaw, n_cut, xy_yaw);
            if (u.u_cutout_half >= 0)   glUniform2fv(u.u_cutout_half, n_cut, half_xy);
        }
        if (u.u_glb_height >= 0)      glUniform1i(u.u_glb_height, 0);
        if (u.u_glb_albedo >= 0)      glUniform1i(u.u_glb_albedo, 1);
        if (u.u_light_count >= 0)     glUniform1i(u.u_light_count, light_count);
        if (light_count > 0) {
            if (u.u_light_pos_rad >= 0)  glUniform4fv(u.u_light_pos_rad, light_count, light_pos_rad);
            if (u.u_light_col_fall >= 0) glUniform4fv(u.u_light_col_fall, light_count, light_col_fall);
        }
    };

    glDisable(GL_CULL_FACE);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, hm.height_tex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, hm.albedo_tex);

    // Pass 1: GPU 3D Cubic Bezier Curved Solid Grass Blades
    glUseProgram(gs.program);
    bindCommonUniforms(gs.grass_u);
    glBindVertexArray(gs.vao);
    glDrawElementsInstanced(
        GL_TRIANGLES,
        gs.index_count,
        GL_UNSIGNED_INT,
        nullptr,
        DynamicGrassState::kGridN * DynamicGrassState::kGridN
    );

    // Pass 2: 3D Solid Wildflower Blossoms (when enabled & not Winter)
    if (flower_ratio > 0.01f && season_mode != 3 && gs.flower_prog && gs.flower_vao) {
        glUseProgram(gs.flower_prog);
        bindCommonUniforms(gs.flower_u);
        glBindVertexArray(gs.flower_vao);
        glDrawElementsInstanced(
            GL_TRIANGLES,
            gs.flower_index_count,
            GL_UNSIGNED_INT,
            nullptr,
            DynamicGrassState::kFlowerGridN * DynamicGrassState::kFlowerGridN
        );
    }

    if (prev_cull) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_tex1));
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_tex0));
    glActiveTexture(static_cast<GLenum>(prev_active));
    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glUseProgram(static_cast<GLuint>(prev_prog));
}

} // namespace

void setInRealmGrassCutouts(const std::vector<GrassCutoutObb>& cutouts) {
    auto& gs = grassState();
    std::lock_guard<std::mutex> lk(gs.mtx);
    gs.cutouts = cutouts;
}

void setInRealmGrassDensity(float density) {
    auto& gs = grassState();
    std::lock_guard<std::mutex> lk(gs.mtx);
    gs.density = std::clamp(density, 0.0f, 2.0f);
}

float getInRealmGrassDensity() {
    auto& gs = grassState();
    std::lock_guard<std::mutex> lk(gs.mtx);
    return gs.density;
}

void setInRealmGrassHeight(float height_m) {
    auto& gs = grassState();
    std::lock_guard<std::mutex> lk(gs.mtx);
    gs.height_m = std::clamp(height_m, 0.0f, 4.80f);
}

float getInRealmGrassHeight() {
    auto& gs = grassState();
    std::lock_guard<std::mutex> lk(gs.mtx);
    return gs.height_m;
}

void setInRealmGrassSway(float sway) {
    auto& gs = grassState();
    std::lock_guard<std::mutex> lk(gs.mtx);
    gs.sway = std::clamp(sway, 0.0f, 2.0f);
}

float getInRealmGrassSway() {
    auto& gs = grassState();
    std::lock_guard<std::mutex> lk(gs.mtx);
    return gs.sway;
}

void setInRealmGrassMaxElev(float max_elev_m) {
    auto& gs = grassState();
    std::lock_guard<std::mutex> lk(gs.mtx);
    gs.max_elev_m = std::clamp(max_elev_m, -5.0f, 30.0f);
}

float getInRealmGrassMaxElev() {
    auto& gs = grassState();
    std::lock_guard<std::mutex> lk(gs.mtx);
    return gs.max_elev_m;
}

void setInRealmGrassFlowerRatio(float ratio) {
    auto& gs = grassState();
    std::lock_guard<std::mutex> lk(gs.mtx);
    gs.flower_ratio = std::clamp(ratio, 0.0f, 1.0f);
}

float getInRealmGrassFlowerRatio() {
    auto& gs = grassState();
    std::lock_guard<std::mutex> lk(gs.mtx);
    return gs.flower_ratio;
}

void randomizeInRealmGrassSeed() {
    auto& gs = grassState();
    std::lock_guard<std::mutex> lk(gs.mtx);
    static uint32_t s_grng = 0x3D71B2A5u;
    s_grng = s_grng * 1664525u + 1013904223u;
    gs.grass_seed = static_cast<int>((s_grng >> 8) % 9991u) + 1;
}

void setInRealmGrassSeed(int seed) {
    auto& gs = grassState();
    std::lock_guard<std::mutex> lk(gs.mtx);
    gs.grass_seed = std::max(1, seed);
}

int getInRealmGrassSeed() {
    auto& gs = grassState();
    std::lock_guard<std::mutex> lk(gs.mtx);
    return gs.grass_seed;
}

void setInRealmRainWetness(float wetness) {
    auto& st = glbState();
    std::lock_guard<std::mutex> lk(st.pending_mtx);
    st.rain_wetness = std::clamp(wetness, 0.0f, 1.0f);
}

void setInRealmHaze(float density, const float rgb[3]) {
    auto& st = glbState();
    std::lock_guard<std::mutex> lk(st.pending_mtx);
    st.haze_density = std::clamp(density, 0.0f, 1.0f);
    if (rgb) {
        st.haze_color[0] = std::clamp(rgb[0], 0.0f, 2.0f);
        st.haze_color[1] = std::clamp(rgb[1], 0.0f, 2.0f);
        st.haze_color[2] = std::clamp(rgb[2], 0.0f, 2.0f);
    }
}

void setInRealmWeatherSnow(float snow) {
    auto& st = glbState();
    st.weather_snow = std::clamp(snow, 0.0f, 1.0f);
}

float getInRealmWeatherSnow() {
    return glbState().weather_snow;
}

float getInRealmRainWetness() {
    auto& st = glbState();
    std::lock_guard<std::mutex> lk(st.pending_mtx);
    return st.rain_wetness;
}

void setInRealmPlanarReflectionTex(unsigned int tex_id, int vp_w, int vp_h) {
    auto& st = glbState();
    std::lock_guard<std::mutex> lk(st.pending_mtx);
    st.ext_planar_refl_tex = static_cast<GLuint>(tex_id);
    st.ext_planar_vp_w = vp_w;
    st.ext_planar_vp_h = vp_h;
}

void setInRealmPointLights(const float* pos_rad_xyzw, const float* col_fall_rgbw, int count) {
    auto& st = glbState();
    std::lock_guard<std::mutex> lk(st.pending_mtx);
    const int n = std::clamp(count, 0, GlbRenderState::kMaxPointLights);
    st.point_light_count = n;
    if (n > 0 && pos_rad_xyzw && col_fall_rgbw) {
        std::memcpy(st.point_light_pos_rad, pos_rad_xyzw, static_cast<size_t>(n) * 4 * sizeof(float));
        std::memcpy(st.point_light_col_fall, col_fall_rgbw, static_cast<size_t>(n) * 4 * sizeof(float));
    }
}

namespace {
struct SlPuddleState {
    GLuint prog = 0;
    GLuint vao = 0;
    GLuint vbo = 0;
    bool attempted = false;
    GLint u_vp = -1;
    GLint u_cam_pos = -1;
    GLint u_sun_dir = -1;
    GLint u_time = -1;
    GLint u_wetness = -1;
    GLint u_snow_amount = -1;
    GLint u_planar_refl = -1;
    GLint u_has_planar_refl = -1;
    GLint u_viewport_size = -1;
    GLint u_obb0 = -1; // (cx, cy, top_z, hx)
    GLint u_obb1 = -1; // (hy, cos_y, sin_y, 0)
    GLint u_light_count = -1;
    GLint u_light_pos_rad = -1;
    GLint u_light_col_fall = -1;
    GLint u_roof_count = -1;
    GLint u_roof_xy_yaw = -1;
    GLint u_roof_half_z = -1;
};

SlPuddleState& slPuddleState() {
    static SlPuddleState ps;
    return ps;
}

static const char* kSlPuddleVS = R"GLSL(
#version 330 core
layout(location = 0) in vec2 a_uv; // [-1..1, -1..1]
uniform mat4 u_vp;
uniform vec4 u_obb0; // (cx, cy, top_z, hx)
uniform vec4 u_obb1; // (hy, cos_y, sin_y, 0)
out vec2 v_local_uv;
out vec3 v_world_pos;
void main() {
    float lx = a_uv.x * u_obb0.w;
    float ly = a_uv.y * u_obb1.x;
    float wx = u_obb0.x + lx * u_obb1.y - ly * u_obb1.z;
    float wy = u_obb0.y + lx * u_obb1.z + ly * u_obb1.y;
    float wz = u_obb0.z + 0.012;
    v_local_uv = a_uv;
    v_world_pos = vec3(wx, wy, wz);
    gl_Position = u_vp * vec4(v_world_pos, 1.0);
}
)GLSL";

static const char* kSlPuddleFS = R"GLSL(
#version 330 core
in vec2 v_local_uv;
in vec3 v_world_pos;

uniform vec3 u_cam_pos;
uniform vec3 u_sun_dir;
uniform float u_time;
uniform float u_wetness;
uniform float u_snow_amount;
uniform sampler2D u_planar_refl;
uniform int u_has_planar_refl;
uniform vec2 u_viewport_size;
uniform int u_light_count;
uniform vec4 u_light_pos_rad[16];
uniform vec4 u_light_col_fall[16];
uniform int u_roof_count;
uniform vec4 u_roof_xy_yaw[32]; // (cx, cy, cos(-yaw), sin(-yaw))
uniform vec3 u_roof_half_z[32]; // (hx, hy, top_z)

out vec4 FragColor;

float hash21p(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}
float vnoise_p(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(
        mix(hash21p(i), hash21p(i + vec2(1.0, 0.0)), f.x),
        mix(hash21p(i + vec2(0.0, 1.0)), hash21p(i + vec2(1.0, 1.0)), f.x),
        f.y
    );
}

void main() {
    // Per-pixel roof cutout: any pixel directly underneath a higher SL roof stays dry & snow-free, with a soft edge so no hard ruler line cuts the yard!
    float roof_mask = 1.0;
    for (int ri = 0; ri < u_roof_count && ri < 32; ++ri) {
        if (u_roof_half_z[ri].z > v_world_pos.z + 0.45) {
            vec4 rc = u_roof_xy_yaw[ri];
            vec2 d = v_world_pos.xy - rc.xy;
            vec2 ld = vec2(d.x * rc.z - d.y * rc.w, d.x * rc.w + d.y * rc.z);
            float ox = abs(ld.x) - u_roof_half_z[ri].x;
            float oy = abs(ld.y) - u_roof_half_z[ri].y;
            float inside_dist = -max(ox, oy); // > 0 inside roof footprint
            if (inside_dist > 0.25) {
                discard;
            }
            if (inside_dist > -0.15) {
                roof_mask = min(roof_mask, 1.0 - smoothstep(-0.15, 0.25, inside_dist));
            }
        }
    }

    float edge = min(1.0 - abs(v_local_uv.x), 1.0 - abs(v_local_uv.y));
    float edge_fade = smoothstep(0.0, 0.008, edge) * roof_mask;
    vec3 V = normalize(u_cam_pos - v_world_pos);
    vec3 L = normalize(u_sun_dir);
    float day_factor = smoothstep(-0.14, 0.18, L.z);

    // Snow / Winter mode: accumulate soft natural matte snow cover on exposed outdoor SL floors
    if (u_snow_amount > 0.02) {
        float sn = vnoise_p(v_world_pos.xy * 0.28) * 0.55 + vnoise_p(v_world_pos.xy * 1.15) * 0.30 + vnoise_p(v_world_pos.xy * 3.80) * 0.15;
        float snow_cov = smoothstep(0.14, 0.52, sn + (u_snow_amount - 0.5) * 0.45) * clamp(u_snow_amount, 0.0, 1.0) * edge_fade;
        if (snow_cov < 0.02) {
            discard;
        }
        // Pure calm matte snow with ZERO sparkle glare (alpha channel untouched by glBlendFuncSeparate -> zero SL HDR bloom)
        vec3 snow_base = vec3(0.64, 0.68, 0.74);
        vec3 env_lit = mix(vec3(0.055, 0.072, 0.110), vec3(0.38 + 0.24 * max(L.z, 0.0)), day_factor);
        vec3 pt_lit = vec3(0.0);
        for (int li = 0; li < u_light_count && li < 16; ++li) {
            vec3 to_l = u_light_pos_rad[li].xyz - v_world_pos;
            float rad = max(u_light_pos_rad[li].w, 0.1);
            float dist = length(to_l);
            if (dist < rad) {
                float att = pow(clamp(1.0 - dist / rad, 0.0, 1.0), clamp(u_light_col_fall[li].w, 0.5, 3.0));
                pt_lit += u_light_col_fall[li].rgb * att * 0.45;
            }
        }
        vec3 col = snow_base * (env_lit + pt_lit);
        col = col / (vec3(1.0) + 0.40 * col);
        FragColor = vec4(col, clamp(snow_cov * 0.78, 0.0, 0.78));
        return;
    }

    // Distinct organic mirror puddles (no full-floor matte gray veil at steep angles)
    float pn = vnoise_p(v_world_pos.xy * 0.19) * 0.62 + vnoise_p(v_world_pos.xy * 0.48) * 0.38;
    float pool = smoothstep(0.46, 0.68, pn);
    float puddle = pool * clamp(u_wetness, 0.0, 1.0) * edge_fade;
    if (puddle < 0.02) {
        discard;
    }

    // Organic, randomly-jittered, clearly visible raindrop ripples on SL floor puddles
    vec2 rgrid = v_world_pos.xy * 0.62;
    vec2 rcell = floor(rgrid);
    float cell_seed = hash21p(rcell * 1.37 + vec2(4.1, 9.2));
    float r_rate = 0.62 + cell_seed * 0.68;
    float t_shift = u_time * r_rate + cell_seed * 23.0;
    float t_cycle = floor(t_shift);
    float r_active = step(0.78, hash21p(rcell + vec2(t_cycle * 17.3, t_cycle * 11.7)));
    vec2 rjitter = vec2(hash21p(rcell + vec2(t_cycle * 2.1, 1.3)), hash21p(rcell + vec2(3.7, t_cycle * 1.9))) - 0.5;
    vec2 rlocal = fract(rgrid) - 0.5 - rjitter * 0.72;
    float rphase = fract(t_shift);
    float r_max = 0.18 + hash21p(rcell + vec2(t_cycle, 5.9)) * 0.24;
    float rdist = length(rlocal);
    float ring = sin((rdist - rphase * r_max) * 34.0) * exp(-abs(rdist - rphase * r_max) * 14.0) * (1.0 - rphase);
    float ripple = ring * r_active * smoothstep(r_max + 0.08, 0.03, rdist) * puddle * 1.15;
    vec2 rn_xy = normalize(rlocal + vec2(1e-4)) * ripple * 0.022;
    vec3 N = normalize(vec3(rn_xy.x * 4.0, rn_xy.y * 4.0, 1.0));

    // Subtle linear sky reflection so close-up downward views still show glossy puddles (never white snow)
    float view_grazing = clamp(1.0 - max(dot(N, V), 0.01), 0.0, 1.0);
    vec3 sky_zenith = mix(vec3(0.006, 0.010, 0.018), vec3(0.022, 0.034, 0.052), day_factor);
    vec3 sky_horiz  = mix(vec3(0.014, 0.022, 0.038), vec3(0.060, 0.088, 0.130), day_factor);
    vec3 refl = mix(sky_zenith, sky_horiz, pow(view_grazing, 1.6));
    float refl_hit = 0.0;
    if (u_has_planar_refl > 0 && u_viewport_size.x > 1.0 && u_viewport_size.y > 1.0) {
        vec2 suv = clamp(gl_FragCoord.xy / u_viewport_size + rn_xy * 0.55, vec2(0.002), vec2(0.998));
        vec4 pr = texture(u_planar_refl, suv);
        refl_hit = clamp(pr.a, 0.0, 1.0);
        refl = mix(refl, pr.rgb * 1.15, refl_hit * 0.98);
    }

    // Tight crisp specular highlight on wet mirror puddles (no wide milky smear!)
    vec3 spec = vec3(0.0);
    if (day_factor > 0.02) {
        vec3 H = normalize(L + V);
        spec += vec3(0.95, 0.92, 0.86) * pow(max(dot(N, H), 0.0), 220.0) * day_factor * 0.90;
    }
    for (int li = 0; li < u_light_count && li < 16; ++li) {
        vec3 to_l = u_light_pos_rad[li].xyz - v_world_pos;
        float rad = max(u_light_pos_rad[li].w, 0.1);
        float dist = length(to_l);
        if (dist < rad * 1.35) {
            vec3 ldir = to_l / max(dist, 1e-4);
            float att = pow(clamp(1.0 - dist / (rad * 1.35), 0.0, 1.0), clamp(u_light_col_fall[li].w, 0.5, 2.5));
            vec3 H = normalize(ldir + V);
            spec += u_light_col_fall[li].rgb * pow(max(dot(N, H), 0.0), 120.0) * att * 1.35;
        }
    }

    float fres = clamp(0.36 + 0.52 * pow(view_grazing, 1.6), 0.36, 0.88);
    float spec_boost = clamp(length(spec) * 1.5, 0.0, 0.45);
    vec3 col = refl + spec + vec3(0.30, 0.36, 0.44) * abs(ripple);
    float alpha = clamp(puddle * (mix(fres * 0.60, max(fres, 0.82), refl_hit) + spec_boost), 0.0, 0.90);
    FragColor = vec4(col, alpha);
}
)GLSL";

bool ensureSlPuddleResources() {
    auto& ps = slPuddleState();
    if (ps.prog && ps.vao) return true;
    if (ps.attempted) return false;
    ps.attempted = true;

    GLuint vs = compileStage(GL_VERTEX_SHADER, kSlPuddleVS);
    GLuint fs = compileStage(GL_FRAGMENT_SHADER, kSlPuddleFS);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return false;
    }
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = GL_FALSE;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        glDeleteProgram(prog);
        return false;
    }
    ps.prog = prog;
    ps.u_vp = glGetUniformLocation(prog, "u_vp");
    ps.u_cam_pos = glGetUniformLocation(prog, "u_cam_pos");
    ps.u_sun_dir = glGetUniformLocation(prog, "u_sun_dir");
    ps.u_time = glGetUniformLocation(prog, "u_time");
    ps.u_wetness = glGetUniformLocation(prog, "u_wetness");
    ps.u_snow_amount = glGetUniformLocation(prog, "u_snow_amount");
    ps.u_planar_refl = glGetUniformLocation(prog, "u_planar_refl");
    ps.u_has_planar_refl = glGetUniformLocation(prog, "u_has_planar_refl");
    ps.u_viewport_size = glGetUniformLocation(prog, "u_viewport_size");
    ps.u_obb0 = glGetUniformLocation(prog, "u_obb0");
    ps.u_obb1 = glGetUniformLocation(prog, "u_obb1");
    ps.u_light_count = glGetUniformLocation(prog, "u_light_count");
    ps.u_light_pos_rad = glGetUniformLocation(prog, "u_light_pos_rad");
    ps.u_light_col_fall = glGetUniformLocation(prog, "u_light_col_fall");
    ps.u_roof_count = glGetUniformLocation(prog, "u_roof_count");
    ps.u_roof_xy_yaw = glGetUniformLocation(prog, "u_roof_xy_yaw");
    ps.u_roof_half_z = glGetUniformLocation(prog, "u_roof_half_z");

    const float quad[12] = {
        -1.0f, -1.0f,  1.0f, -1.0f,  1.0f,  1.0f,
        -1.0f, -1.0f,  1.0f,  1.0f, -1.0f,  1.0f
    };
    GLint prev_vao = 0, prev_vbo = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_vbo);
    glGenVertexArrays(1, &ps.vao);
    glBindVertexArray(ps.vao);
    glGenBuffers(1, &ps.vbo);
    glBindBuffer(GL_ARRAY_BUFFER, ps.vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), (void*)0);
    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prev_vbo));
    return true;
}
} // namespace

void renderInRealmSlFloorPuddles(
    const float* floor_obbs_8f,
    int floor_count,
    const float* roof_xy_yaw_4f,
    const float* roof_half_z_3f,
    int roof_count,
    const float cam_pos[3],
    unsigned int refl_tex,
    int vp_w,
    int vp_h,
    float wetness,
    float snow_amount)
{
    if (!floor_obbs_8f || floor_count <= 0 || (wetness <= 0.02f && snow_amount <= 0.02f)) return;
    if (!ensureSlPuddleResources()) return;
    auto& ps = slPuddleState();
    auto& st = glbState();

    float sun_dir[3] = {0.45f, 0.35f, 0.82f};
    int light_count = 0;
    float light_pos_rad[GlbRenderState::kMaxPointLights * 4] = {};
    float light_col_fall[GlbRenderState::kMaxPointLights * 4] = {};
    {
        std::lock_guard<std::mutex> lk(st.pending_mtx);
        sun_dir[0] = st.sun_dir[0];
        sun_dir[1] = st.sun_dir[1];
        sun_dir[2] = st.sun_dir[2];
        light_count = st.point_light_count;
        if (light_count > 0) {
            std::memcpy(light_pos_rad, st.point_light_pos_rad, static_cast<size_t>(light_count) * 4 * sizeof(float));
            std::memcpy(light_col_fall, st.point_light_col_fall, static_cast<size_t>(light_count) * 4 * sizeof(float));
        }
    }

    float mv[16], proj[16], vp[16];
    for (int i = 0; i < 16; ++i) {
        mv[i] = static_cast<float>(gGLModelView[i]);
        proj[i] = static_cast<float>(gGLProjection[i]);
    }
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) sum += proj[k * 4 + row] * mv[col * 4 + k];
            vp[col * 4 + row] = sum;
        }
    }

    static const auto s_puddle_t0 = std::chrono::steady_clock::now();
    const float t_sec = std::chrono::duration<float>(std::chrono::steady_clock::now() - s_puddle_t0).count();

    GLint prev_prog = 0, prev_vao = 0, prev_active = 0, prev_tex0 = 0;
    GLint prev_src_rgb = GL_SRC_ALPHA, prev_dst_rgb = GL_ONE_MINUS_SRC_ALPHA;
    GLint prev_src_a = GL_ZERO, prev_dst_a = GL_ONE;
    GLboolean prev_blend = glIsEnabled(GL_BLEND);
    GLboolean prev_cull = glIsEnabled(GL_CULL_FACE);
    GLboolean prev_depth = glIsEnabled(GL_DEPTH_TEST);
    GLboolean prev_dmask = GL_TRUE;
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glGetIntegerv(GL_BLEND_SRC_RGB, &prev_src_rgb);
    glGetIntegerv(GL_BLEND_DST_RGB, &prev_dst_rgb);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &prev_src_a);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &prev_dst_a);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex0);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &prev_dmask);

    glEnable(GL_BLEND);
    // Preserve dst alpha (SL HDR Glow/Bloom channel) so snow/puddles NEVER emit white bloom!
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);

    glUseProgram(ps.prog);
    glUniformMatrix4fv(ps.u_vp, 1, GL_FALSE, vp);
    glUniform3fv(ps.u_cam_pos, 1, cam_pos);
    glUniform3fv(ps.u_sun_dir, 1, sun_dir);
    glUniform1f(ps.u_time, t_sec);
    glUniform1f(ps.u_wetness, wetness);
    glUniform1f(ps.u_snow_amount, snow_amount);
    glUniform1i(ps.u_light_count, light_count);
    if (light_count > 0) {
        glUniform4fv(ps.u_light_pos_rad, light_count, light_pos_rad);
        glUniform4fv(ps.u_light_col_fall, light_count, light_col_fall);
    }
    const int n_roofs = (roof_xy_yaw_4f && roof_half_z_3f) ? std::clamp(roof_count, 0, 32) : 0;
    glUniform1i(ps.u_roof_count, n_roofs);
    if (n_roofs > 0) {
        glUniform4fv(ps.u_roof_xy_yaw, n_roofs, roof_xy_yaw_4f);
        glUniform3fv(ps.u_roof_half_z, n_roofs, roof_half_z_3f);
    }
    if (refl_tex != 0 && vp_w > 0 && vp_h > 0) {
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(refl_tex));
        glUniform1i(ps.u_planar_refl, 0);
        glUniform1i(ps.u_has_planar_refl, 1);
        glUniform2f(ps.u_viewport_size, static_cast<float>(vp_w), static_cast<float>(vp_h));
    } else {
        glUniform1i(ps.u_has_planar_refl, 0);
        glUniform2f(ps.u_viewport_size, 1.0f, 1.0f);
    }

    glBindVertexArray(ps.vao);
    for (int i = 0; i < floor_count; ++i) {
        const float* o = floor_obbs_8f + i * 8;
        glUniform4f(ps.u_obb0, o[0], o[1], o[2], o[3]);
        glUniform4f(ps.u_obb1, o[4], o[5], o[6], o[7]);
        glDrawArrays(GL_TRIANGLES, 0, 6);
    }

    glDepthMask(prev_dmask);
    glBlendFuncSeparate(static_cast<GLenum>(prev_src_rgb), static_cast<GLenum>(prev_dst_rgb),
                        static_cast<GLenum>(prev_src_a), static_cast<GLenum>(prev_dst_a));
    if (!prev_depth) glDisable(GL_DEPTH_TEST);
    if (prev_cull) glEnable(GL_CULL_FACE);
    if (!prev_blend) glDisable(GL_BLEND);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_tex0));
    glActiveTexture(static_cast<GLenum>(prev_active));
    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glUseProgram(static_cast<GLuint>(prev_prog));
}

namespace {
struct SlWallRainState {
    GLuint prog = 0;
    GLuint vao = 0;
    GLuint vbo = 0;
    bool attempted = false;
    GLint u_vp = -1;
    GLint u_cam_pos = -1;
    GLint u_sun_dir = -1;
    GLint u_time = -1;
    GLint u_wetness = -1;
    GLint u_wall0 = -1; // (cx, cy, cz, half_w)
    GLint u_wall1 = -1; // (half_h, tx, ty, is_glass)
    GLint u_wall_n = -1; // (nx, ny, 0)
    GLint u_light_count = -1;
    GLint u_light_pos_rad = -1;
    GLint u_light_col_fall = -1;
    GLint u_roof_count = -1;
    GLint u_roof_xy_yaw = -1;
    GLint u_roof_half_z = -1;
};

SlWallRainState& slWallRainState() {
    static SlWallRainState ws;
    return ws;
}

static const char* kSlWallRainVS = R"GLSL(
#version 330 core
layout(location = 0) in vec2 a_uv; // [-1..1, -1..1]
uniform mat4 u_vp;
uniform vec4 u_wall0; // (cx, cy, cz, half_w)
uniform vec4 u_wall1; // (half_h, tx, ty, is_glass)
out vec2 v_local_uv;
out vec2 v_meter_uv;
out vec3 v_world_pos;
void main() {
    float du = a_uv.x * u_wall0.w;
    float dv = a_uv.y * u_wall1.x;
    vec3 wp = vec3(
        u_wall0.x + du * u_wall1.y,
        u_wall0.y + du * u_wall1.z,
        u_wall0.z + dv
    );
    v_local_uv = a_uv;
    v_meter_uv = vec2(du, wp.z);
    v_world_pos = wp;
    gl_Position = u_vp * vec4(wp, 1.0);
}
)GLSL";

static const char* kSlWallRainFS = R"GLSL(
#version 330 core
in vec2 v_local_uv;
in vec2 v_meter_uv;
in vec3 v_world_pos;

uniform vec3 u_cam_pos;
uniform vec3 u_sun_dir;
uniform float u_time;
uniform float u_wetness;
uniform vec3 u_wall_n;
uniform int u_light_count;
uniform vec4 u_light_pos_rad[16];
uniform vec4 u_light_col_fall[16];

out vec4 FragColor;

float hash21w(vec2 p) {
    p = fract(p * vec2(127.1, 311.7));
    p += dot(p, p + 34.23);
    return fract(p.x * p.y);
}

void main() {
    float edge = min(1.0 - abs(v_local_uv.x), 1.0 - abs(v_local_uv.y));
    float edge_fade = smoothstep(0.0, 0.04, edge);
    float wet = clamp(u_wetness, 0.0, 1.0) * edge_fade;
    if (wet <= 0.02) discard;

    // Sparse, delicate, low-brightness downward rain streaks (30% density, subtle glass sheen)
    float streak_acc = 0.0;
    float bead_acc = 0.0;
    for (int layer = 0; layer < 2; ++layer) {
        float sx = (layer == 0) ? 6.5 : 11.5;
        float sy_scale = (layer == 0) ? 0.55 : 0.85;
        float col_id = floor(v_meter_uv.x * sx + float(layer) * 41.3);
        float col_r = hash21w(vec2(col_id, float(layer) * 19.7 + 3.1));
        float wobble = sin(v_meter_uv.y * 5.2 + col_r * 23.0) * 0.11;
        float fx = fract(v_meter_uv.x * sx) - 0.5 + (col_r - 0.5) * 0.34 + wobble;
        float spd = (0.042 + 0.068 * col_r) * (layer == 0 ? 1.0 : 0.65);
        // Droplet head at BOTTOM (sy~0.08), slender wet trail ABOVE it, creeping very slowly downward (-Z)
        float sy = fract(v_meter_uv.y * sy_scale + u_time * spd + sin(u_time * 0.75 + col_r * 13.0) * 0.025 + col_r * 17.3);
        float trail_w = mix(0.050, 0.015, sy);
        float trail = (1.0 - smoothstep(0.0, trail_w, abs(fx))) * smoothstep(0.02, 0.09, sy) * (1.0 - smoothstep(0.16, 0.74, sy));
        float bead_d = length(vec2(fx * 2.2, (sy - 0.075) * 5.2));
        float bead = 1.0 - smoothstep(0.06, 0.19, bead_d);
        // 30% of original density (only ~21% of columns active)
        float active_col = step(0.79, hash21w(vec2(col_id, floor(u_time * 0.035 + col_r * 9.0))));
        streak_acc += trail * active_col * (layer == 0 ? 0.75 : 0.45);
        bead_acc += bead * active_col;
    }

    float mask = clamp(streak_acc * 0.48 + bead_acc * 0.95, 0.0, 1.0) * wet;
    if (mask < 0.03) discard;

    vec3 N = normalize(u_wall_n);
    vec3 V = normalize(u_cam_pos - v_world_pos);
    if (dot(N, V) < 0.0) N = -N;
    vec3 L = normalize(u_sun_dir);
    float day_factor = smoothstep(-0.14, 0.18, L.z);

    vec3 base_drop = mix(vec3(0.08, 0.11, 0.16), vec3(0.32, 0.38, 0.45), day_factor);
    vec3 H = normalize(L + V);
    vec3 spec = vec3(0.55, 0.58, 0.62) * pow(max(dot(N, H), 0.0), 56.0) * day_factor * 0.30;
    for (int li = 0; li < u_light_count && li < 16; ++li) {
        vec3 to_l = u_light_pos_rad[li].xyz - v_world_pos;
        float rad = max(u_light_pos_rad[li].w, 0.1);
        float dist = length(to_l);
        if (dist < rad * 1.25) {
            vec3 ldir = to_l / max(dist, 1e-4);
            float att = pow(clamp(1.0 - dist / (rad * 1.25), 0.0, 1.0), clamp(u_light_col_fall[li].w, 0.5, 2.5));
            vec3 lh = normalize(ldir + V);
            spec += u_light_col_fall[li].rgb * (0.14 + pow(max(dot(N, lh), 0.0), 36.0) * 0.55) * att;
        }
    }

    vec3 col = base_drop * (0.45 + 0.40 * bead_acc) + spec * (0.35 + 0.60 * bead_acc);
    float alpha = clamp((streak_acc * 0.14 + bead_acc * 0.32) * wet, 0.0, 0.36);
    FragColor = vec4(col, alpha);
}
)GLSL";

bool ensureSlWallRainResources() {
    auto& ws = slWallRainState();
    if (ws.prog && ws.vao) return true;
    if (ws.attempted) return false;
    ws.attempted = true;

    GLuint vs = compileStage(GL_VERTEX_SHADER, kSlWallRainVS);
    GLuint fs = compileStage(GL_FRAGMENT_SHADER, kSlWallRainFS);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return false;
    }
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = GL_FALSE;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        glDeleteProgram(prog);
        return false;
    }
    ws.prog = prog;
    ws.u_vp = glGetUniformLocation(prog, "u_vp");
    ws.u_cam_pos = glGetUniformLocation(prog, "u_cam_pos");
    ws.u_sun_dir = glGetUniformLocation(prog, "u_sun_dir");
    ws.u_time = glGetUniformLocation(prog, "u_time");
    ws.u_wetness = glGetUniformLocation(prog, "u_wetness");
    ws.u_wall0 = glGetUniformLocation(prog, "u_wall0");
    ws.u_wall1 = glGetUniformLocation(prog, "u_wall1");
    ws.u_wall_n = glGetUniformLocation(prog, "u_wall_n");
    ws.u_light_count = glGetUniformLocation(prog, "u_light_count");
    ws.u_light_pos_rad = glGetUniformLocation(prog, "u_light_pos_rad");
    ws.u_light_col_fall = glGetUniformLocation(prog, "u_light_col_fall");

    const float quad[12] = {
        -1.0f, -1.0f,  1.0f, -1.0f,  1.0f,  1.0f,
        -1.0f, -1.0f,  1.0f,  1.0f, -1.0f,  1.0f
    };
    GLint prev_vao = 0, prev_vbo = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_vbo);
    glGenVertexArrays(1, &ws.vao);
    glBindVertexArray(ws.vao);
    glGenBuffers(1, &ws.vbo);
    glBindBuffer(GL_ARRAY_BUFFER, ws.vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), (void*)0);
    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prev_vbo));
    return true;
}
} // namespace

void renderInRealmSlWallRainStreaks(
    const float* wall_quads_10f,
    int wall_count,
    const float cam_pos[3],
    float wetness)
{
    if (!wall_quads_10f || wall_count <= 0 || wetness <= 0.02f) return;
    if (!ensureSlWallRainResources()) return;
    auto& ws = slWallRainState();
    auto& st = glbState();

    float sun_dir[3] = {0.45f, 0.35f, 0.82f};
    int light_count = 0;
    float light_pos_rad[GlbRenderState::kMaxPointLights * 4] = {};
    float light_col_fall[GlbRenderState::kMaxPointLights * 4] = {};
    {
        std::lock_guard<std::mutex> lk(st.pending_mtx);
        sun_dir[0] = st.sun_dir[0];
        sun_dir[1] = st.sun_dir[1];
        sun_dir[2] = st.sun_dir[2];
        light_count = st.point_light_count;
        if (light_count > 0) {
            std::memcpy(light_pos_rad, st.point_light_pos_rad, static_cast<size_t>(light_count) * 4 * sizeof(float));
            std::memcpy(light_col_fall, st.point_light_col_fall, static_cast<size_t>(light_count) * 4 * sizeof(float));
        }
    }

    float mv[16], proj[16], vp[16];
    for (int i = 0; i < 16; ++i) {
        mv[i] = static_cast<float>(gGLModelView[i]);
        proj[i] = static_cast<float>(gGLProjection[i]);
    }
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) sum += proj[k * 4 + row] * mv[col * 4 + k];
            vp[col * 4 + row] = sum;
        }
    }

    static const auto s_wall_t0 = std::chrono::steady_clock::now();
    const float t_sec = std::chrono::duration<float>(std::chrono::steady_clock::now() - s_wall_t0).count();

    GLint prev_prog = 0, prev_vao = 0;
    GLint prev_src_rgb = GL_SRC_ALPHA, prev_dst_rgb = GL_ONE_MINUS_SRC_ALPHA;
    GLint prev_src_a = GL_ZERO, prev_dst_a = GL_ONE;
    GLboolean prev_blend = glIsEnabled(GL_BLEND);
    GLboolean prev_cull = glIsEnabled(GL_CULL_FACE);
    GLboolean prev_depth = glIsEnabled(GL_DEPTH_TEST);
    GLboolean prev_dmask = GL_TRUE;
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_BLEND_SRC_RGB, &prev_src_rgb);
    glGetIntegerv(GL_BLEND_DST_RGB, &prev_dst_rgb);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &prev_src_a);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &prev_dst_a);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &prev_dmask);

    glEnable(GL_BLEND);
    // Preserve dst alpha (SL HDR Glow/Bloom channel) so glass rain streaks never bloom
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);

    glUseProgram(ws.prog);
    glUniformMatrix4fv(ws.u_vp, 1, GL_FALSE, vp);
    glUniform3fv(ws.u_cam_pos, 1, cam_pos);
    glUniform3fv(ws.u_sun_dir, 1, sun_dir);
    glUniform1f(ws.u_time, t_sec);
    glUniform1f(ws.u_wetness, wetness);
    glUniform1i(ws.u_light_count, light_count);
    if (light_count > 0) {
        glUniform4fv(ws.u_light_pos_rad, light_count, light_pos_rad);
        glUniform4fv(ws.u_light_col_fall, light_count, light_col_fall);
    }

    glBindVertexArray(ws.vao);
    for (int i = 0; i < wall_count; ++i) {
        const float* w = wall_quads_10f + i * 10;
        // w = [cx, cy, cz, half_w, half_h, tx, ty, nx, ny, is_glass]
        glUniform4f(ws.u_wall0, w[0], w[1], w[2], w[3]);
        glUniform4f(ws.u_wall1, w[4], w[5], w[6], w[9]);
        glUniform3f(ws.u_wall_n, w[7], w[8], 0.0f);
        glDrawArrays(GL_TRIANGLES, 0, 6);
    }

    glDepthMask(prev_dmask);
    glBlendFuncSeparate(static_cast<GLenum>(prev_src_rgb), static_cast<GLenum>(prev_dst_rgb),
                        static_cast<GLenum>(prev_src_a), static_cast<GLenum>(prev_dst_a));
    if (!prev_depth) glDisable(GL_DEPTH_TEST);
    if (prev_cull) glEnable(GL_CULL_FACE);
    if (!prev_blend) glDisable(GL_BLEND);
    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glUseProgram(static_cast<GLuint>(prev_prog));
}

namespace {
struct SnowFootprintEntry {
    float x = 0.0f, y = 0.0f, z = 0.0f;
    float yaw_rad = 0.0f;
    double created_sec = 0.0;
    bool is_right = false;
};
struct SnowFootprintStore {
    std::mutex mtx;
    std::vector<SnowFootprintEntry> prints;
};
SnowFootprintStore& snowFootprintStore() {
    static SnowFootprintStore s;
    return s;
}
void renderSnowFootprintsPass(double now_sec) {
    std::vector<SnowFootprintEntry> active;
    {
        auto& store = snowFootprintStore();
        std::lock_guard<std::mutex> lk(store.mtx);
        store.prints.erase(
            std::remove_if(store.prints.begin(), store.prints.end(),
                [now_sec](const SnowFootprintEntry& fp) { return (now_sec - fp.created_sec) >= 600.0; }),
            store.prints.end());
        active = store.prints;
    }
    if (active.empty() || !gUIProgram.mProgramObject) return;

    LLGLState blend_state(GL_BLEND, GL_TRUE);
    gGL.setSceneBlendType(LLRender::BT_ALPHA);
    LLGLDepthTest depth_test(GL_TRUE, GL_FALSE, GL_LEQUAL);
    gGL.setColorMask(true, false);

    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.pushMatrix();
    gGL.loadMatrix(gGLModelView);

    gUIProgram.bind();
    if (LLViewerFetchedTexture::sWhiteImagep.notNull()) {
        gGL.getTexUnit(0)->bind(LLViewerFetchedTexture::sWhiteImagep, true);
    }

    gGL.begin(LLRender::TRIANGLES);
    for (const auto& fp : active) {
        const float age = static_cast<float>(now_sec - fp.created_sec);
        // Clear for 9 minutes, then smoothly fade out during minute 9..10 (540s..600s)
        const float fade = (age > 540.0f) ? std::clamp(1.0f - (age - 540.0f) / 60.0f, 0.0f, 1.0f) : 1.0f;
        if (fade <= 0.01f) continue;
        const float alpha = 0.58f * fade;
        const LLColor4U col(LLColor4(0.28f, 0.36f, 0.50f, alpha));
        const float ca = std::cos(fp.yaw_rad);
        const float sa = std::sin(fp.yaw_rad);
        const float rx = 0.16f; // shoe length half
        const float ry = 0.075f; // shoe width half
        const float z = fp.z + 0.028f;
        constexpr int kSegs = 10;
        for (int s = 0; s < kSegs; ++s) {
            const float a0 = static_cast<float>(s) * (6.2831853f / static_cast<float>(kSegs));
            const float a1 = static_cast<float>(s + 1) * (6.2831853f / static_cast<float>(kSegs));
            const float lx0 = std::cos(a0) * rx, ly0 = std::sin(a0) * ry;
            const float lx1 = std::cos(a1) * rx, ly1 = std::sin(a1) * ry;
            const float wx0 = fp.x + lx0 * ca - ly0 * sa;
            const float wy0 = fp.y + lx0 * sa + ly0 * ca;
            const float wx1 = fp.x + lx1 * ca - ly1 * sa;
            const float wy1 = fp.y + lx1 * sa + ly1 * ca;
            gGL.color4ubv(col.mV);
            gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3f(fp.x, fp.y, z);
            gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3f(wx0, wy0, z);
            gGL.texCoord2f(0.5f, 0.5f); gGL.vertex3f(wx1, wy1, z);
        }
    }
    gGL.end();
    gGL.flush();
    gUIProgram.unbind();
    gGL.popMatrix();
    gGL.setColorMask(true, true);
}
} // namespace

void renderInRealmSnowFootprintsPublic(double now_sec) {
    renderSnowFootprintsPass(now_sec);
}

void addInRealmSnowFootprint(float x, float y, float z, float yaw_rad, double now_sec, bool is_right) {
    auto& store = snowFootprintStore();
    std::lock_guard<std::mutex> lk(store.mtx);
    store.prints.erase(
        std::remove_if(store.prints.begin(), store.prints.end(),
            [now_sec](const SnowFootprintEntry& fp) { return (now_sec - fp.created_sec) >= 600.0; }),
        store.prints.end());
    if (store.prints.size() >= 256) {
        store.prints.erase(store.prints.begin());
    }
    SnowFootprintEntry e;
    e.x = x; e.y = y; e.z = z;
    e.yaw_rad = yaw_rad;
    e.created_sec = now_sec;
    e.is_right = is_right;
    store.prints.push_back(e);
}

void clearInRealmSnowFootprints() {
    auto& store = snowFootprintStore();
    std::lock_guard<std::mutex> lk(store.mtx);
    store.prints.clear();
}

bool InRealmSceneBuilder::hasPendingCloudModels() const {
    auto& st = glbState();
    std::lock_guard<std::mutex> lk(st.pending_mtx);
    return !st.pending_models.empty();
}

bool InRealmSceneBuilder::findLargestFlatClearing(
    float& out_world_x,
    float& out_world_y,
    float& out_world_z,
    float min_water_z) const
{
    const auto& hm = glbHeightmapState();
    std::lock_guard<std::mutex> lk(hm.cpu_mtx);
    if (!hm.cpu_valid || hm.cpu_heights.size() != static_cast<size_t>(GlbHeightmapState::kSize * GlbHeightmapState::kSize)) {
        return false;
    }
    constexpr int kS = GlbHeightmapState::kSize; // 512
    constexpr int kCell = 8;                     // 8m x 8m cell
    constexpr int kG = kS / kCell;               // 64 x 64 grid
    std::vector<uint8_t> ok(kG * kG, 0);
    std::vector<float> avg_z(kG * kG, 0.0f);

    for (int gy = 0; gy < kG; ++gy) {
        for (int gx = 0; gx < kG; ++gx) {
            int valid = 0;
            float z_min = 1e9f, z_max = -1e9f, z_sum = 0.0f;
            for (int dy = 0; dy < kCell; ++dy) {
                const int py = gy * kCell + dy;
                for (int dx = 0; dx < kCell; ++dx) {
                    const int px = gx * kCell + dx;
                    const float h = hm.cpu_heights[static_cast<size_t>(py * kS + px)];
                    if (h > -1e4f) {
                        ++valid;
                        if (h < z_min) z_min = h;
                        if (h > z_max) z_max = h;
                        z_sum += h;
                    }
                }
            }
            if (valid >= (kCell * kCell * 85) / 100 && z_min > min_water_z + 0.35f && (z_max - z_min) <= 1.25f) {
                ok[gy * kG + gx] = 1;
                avg_z[gy * kG + gx] = z_sum / static_cast<float>(valid);
            }
        }
    }

    // Largest square DP for maximum flat walkable build pad
    std::vector<int> dp(kG * kG, 0);
    int best_sz = 0, best_gx = kG / 2, best_gy = kG / 2;
    float best_dist2 = 1e18f;
    for (int gy = 0; gy < kG; ++gy) {
        for (int gx = 0; gx < kG; ++gx) {
            if (!ok[gy * kG + gx]) continue;
            int v = 1;
            if (gx > 0 && gy > 0) {
                v = 1 + std::min({dp[(gy - 1) * kG + gx], dp[gy * kG + (gx - 1)], dp[(gy - 1) * kG + (gx - 1)]});
            }
            dp[gy * kG + gx] = v;
            const float cx = static_cast<float>(gx) - (v - 1) * 0.5f;
            const float cy = static_cast<float>(gy) - (v - 1) * 0.5f;
            const float d2 = (cx - kG * 0.5f) * (cx - kG * 0.5f) + (cy - kG * 0.5f) * (cy - kG * 0.5f);
            if (v > best_sz || (v == best_sz && d2 < best_dist2)) {
                best_sz = v;
                best_gx = static_cast<int>(std::round(cx));
                best_gy = static_cast<int>(std::round(cy));
                best_dist2 = d2;
            }
        }
    }
    if (best_sz <= 0) return false;
    const float u = (static_cast<float>(best_gx) + 0.5f) / static_cast<float>(kG);
    const float v = (static_cast<float>(best_gy) + 0.5f) / static_cast<float>(kG);
    out_world_x = hm.cpu_center_x + (u - 0.5f) * (2.0f * GlbHeightmapState::kHalfExtent);
    out_world_y = hm.cpu_center_y + (v - 0.5f) * (2.0f * GlbHeightmapState::kHalfExtent);
    out_world_z = avg_z[std::clamp(best_gy, 0, kG - 1) * kG + std::clamp(best_gx, 0, kG - 1)];
    return true;
}

bool InRealmSceneBuilder::sampleGlbSurfaceHeight(float world_x, float world_y, float& out_surface_z) const {
    auto& hm = glbHeightmapState();
    std::lock_guard<std::mutex> lk(hm.cpu_mtx);
    if (!hm.cpu_valid || hm.cpu_heights.empty()) return false;
    const float span = 2.0f * GlbHeightmapState::kHalfExtent;
    const float u = (world_x - hm.cpu_center_x) / span + 0.5f;
    const float v = (world_y - hm.cpu_center_y) / span + 0.5f;
    if (u < 0.0f || u >= 1.0f || v < 0.0f || v >= 1.0f) return false;

    const float fx = u * static_cast<float>(GlbHeightmapState::kSize - 1);
    const float fy = v * static_cast<float>(GlbHeightmapState::kSize - 1);
    const int x0 = std::clamp(static_cast<int>(std::floor(fx)), 0, GlbHeightmapState::kSize - 1);
    const int y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, GlbHeightmapState::kSize - 1);
    const int x1 = std::min(x0 + 1, GlbHeightmapState::kSize - 1);
    const int y1 = std::min(y0 + 1, GlbHeightmapState::kSize - 1);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);

    const auto at = [&](int x, int y) -> float {
        return hm.cpu_heights[static_cast<size_t>(y) * GlbHeightmapState::kSize + static_cast<size_t>(x)];
    };
    const float h00 = at(x0, y0);
    const float h10 = at(x1, y0);
    const float h01 = at(x0, y1);
    const float h11 = at(x1, y1);
    const float w00 = (1.0f - tx) * (1.0f - ty);
    const float w10 = tx * (1.0f - ty);
    const float w01 = (1.0f - tx) * ty;
    const float w11 = tx * ty;

    float sum_h = 0.0f;
    float sum_w = 0.0f;
    const float hs[4] = {h00, h10, h01, h11};
    const float ws[4] = {w00, w10, w01, w11};
    for (int i = 0; i < 4; ++i) {
        if (hs[i] > -5000.0f) {
            sum_h += hs[i] * ws[i];
            sum_w += ws[i];
        }
    }
    if (sum_w <= 1e-4f) return false;
    out_surface_z = sum_h / sum_w;
    return true;
}

bool pickInRealmGlbSurfacePoint(
    const InRealmSceneBuilder& builder,
    const std::array<float, 3>& ray_origin,
    const std::array<float, 3>& ray_dir,
    std::array<float, 3>& out_hit_point)
{
    // Normalize ray direction
    const float rlen = std::sqrt(ray_dir[0] * ray_dir[0] + ray_dir[1] * ray_dir[1] + ray_dir[2] * ray_dir[2]);
    if (rlen < 1e-6f) return false;
    const float dx = ray_dir[0] / rlen;
    const float dy = ray_dir[1] / rlen;
    const float dz = ray_dir[2] / rlen;

    // Pass 1: Ray-march against the 1024x1024 baked GLB CPU heightmap for exact surface point hit
    float prev_t = 0.25f;
    float t = 0.5f;
    while (t <= 280.0f) {
        const float px = ray_origin[0] + dx * t;
        const float py = ray_origin[1] + dy * t;
        const float pz = ray_origin[2] + dz * t;
        float h = 0.0f;
        if (builder.sampleGlbSurfaceHeight(px, py, h) && pz <= h) {
            // Binary refine between prev_t and t for centimeter-accurate focus point
            float lo = prev_t;
            float hi = t;
            for (int iter = 0; iter < 6; ++iter) {
                const float mid = 0.5f * (lo + hi);
                const float mx = ray_origin[0] + dx * mid;
                const float my = ray_origin[1] + dy * mid;
                const float mz = ray_origin[2] + dz * mid;
                float mh = 0.0f;
                if (builder.sampleGlbSurfaceHeight(mx, my, mh) && mz <= mh) {
                    hi = mid;
                } else {
                    lo = mid;
                }
            }
            const float hit_t = 0.5f * (lo + hi);
            out_hit_point = {
                ray_origin[0] + dx * hit_t,
                ray_origin[1] + dy * hit_t,
                ray_origin[2] + dz * hit_t
            };
            return true;
        }
        prev_t = t;
        t += (t < 40.0f) ? 0.35f : ((t < 120.0f) ? 0.85f : 1.8f);
    }

    // Pass 2: Fallback to GLB item bounding-box center if ray hits an item directly
    const int hit_idx = builder.pickItemByRay(ray_origin, {dx, dy, dz});
    if (hit_idx >= 0) {
        auto items = builder.itemsSnapshot();
        if (hit_idx < static_cast<int>(items.size())) {
            const auto anchor = builder.anchorPosition();
            const float wy = builder.worldYawRad();
            const float cw = std::cos(wy), sw = std::sin(wy);
            const auto& it = items[hit_idx];
            out_hit_point = {
                anchor[0] + (it.position[0] * cw - it.position[1] * sw),
                anchor[1] + (it.position[0] * sw + it.position[1] * cw),
                anchor[2] + it.position[2]
            };
            return true;
        }
    }
    return false;
}

void InRealmSceneBuilder::renderAll(const std::array<float, 3>& camera_pos) {
    std::vector<SceneBuilderItem> items;
    std::array<float, 3> anchor;
    float world_yaw_rad = 0.0f;
    int sel = -1;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (items_.empty()) {
            setGlbHeightmapForWater(0, 0.0f, 0.0f, 1.0f);
            return;
        }
        items = items_;
        anchor = anchor_pos_;
        world_yaw_rad = world_yaw_rad_;
        sel = selected_index_;
    }
    const float cos_wy = std::cos(world_yaw_rad);
    const float sin_wy = std::sin(world_yaw_rad);
    const float world_yaw_deg = world_yaw_rad * (180.0f / 3.14159265358979323846f);

    auto& st = glbState();
    {
        // Prune unused old GPU VRAM FIRST (before uploading new models) so scene switches
        // never hold 2x-3x peak VRAM/RAM simultaneously!
        bool do_prune = false;
        {
            std::lock_guard<std::mutex> plk(st.pending_mtx);
            if (st.prune_unused_gpu) {
                do_prune = true;
                st.prune_unused_gpu = false;
            }
        }
        if (do_prune) {
            std::unordered_set<std::string> active_keys;
            for (const auto& it : items) {
                if (!it.model_key.empty()) active_keys.insert(it.model_key);
            }
            for (auto it = st.gpu_models.begin(); it != st.gpu_models.end(); ) {
                if (active_keys.find(it->first) == active_keys.end()) {
                    for (const auto& gp : it->second.primitives) {
                        if (gp.vao) glDeleteVertexArrays(1, &gp.vao);
                        if (gp.vbo) glDeleteBuffers(1, &gp.vbo);
                        if (gp.ebo) glDeleteBuffers(1, &gp.ebo);
                        if (gp.tex_id) glDeleteTextures(1, &gp.tex_id);
                        if (gp.orig_tex_id && gp.orig_tex_id != gp.tex_id) glDeleteTextures(1, &gp.orig_tex_id);
                    }
                    it = st.gpu_models.erase(it);
                } else {
                    ++it;
                }
            }
        }

        // FPS-adaptive GPU upload throttle: never freeze the Viewer under heavy load.
        // Smooth FPS (>=40): up to 2 models/frame (4ms budget).
        // Medium FPS (22..40): 1 model every 2 frames.
        // Low FPS (12..22): 1 model every 4 frames.
        // Very low FPS (<12): 1 model every 8 frames.
        static auto s_prev_frame_tp = std::chrono::steady_clock::now();
        static float s_ema_frame_ms = 16.6f;
        static int s_throttle_skip = 0;
        const auto upload_t0 = std::chrono::steady_clock::now();
        const float dt_ms = std::clamp(
            std::chrono::duration<float, std::milli>(upload_t0 - s_prev_frame_tp).count(),
            4.0f, 250.0f);
        s_prev_frame_tp = upload_t0;
        s_ema_frame_ms = s_ema_frame_ms * 0.85f + dt_ms * 0.15f;

        int max_per_frame = 1;
        int skip_interval = 1;
        int budget_ms = 4;
        if (s_ema_frame_ms <= 25.0f) {          // >= 40 FPS
            max_per_frame = 2; skip_interval = 1; budget_ms = 4;
        } else if (s_ema_frame_ms <= 45.0f) {   // 22 .. 40 FPS
            max_per_frame = 1; skip_interval = 2; budget_ms = 3;
        } else if (s_ema_frame_ms <= 85.0f) {   // 12 .. 22 FPS
            max_per_frame = 1; skip_interval = 4; budget_ms = 2;
        } else {                                // < 12 FPS
            max_per_frame = 1; skip_interval = 8; budget_ms = 2;
        }

        if (s_throttle_skip > 0) {
            --s_throttle_skip;
        } else {
            int uploaded_this_frame = 0;
            while (uploaded_this_frame < max_per_frame) {
                std::string next_key;
                tinygltf::Model next_mdl;
                {
                    std::lock_guard<std::mutex> plk(st.pending_mtx);
                    if (st.pending_models.empty()) break;
                    auto it = st.pending_models.begin();
                    next_key = it->first;
                    next_mdl = std::move(it->second);
                    st.pending_models.erase(it);
                }
                uploadPendingModelToGpu(next_key, next_mdl);
                ++uploaded_this_frame;
                const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - upload_t0).count();
                if (elapsed_ms >= budget_ms) break;
            }
            if (uploaded_this_frame > 0) {
                s_throttle_skip = skip_interval - 1;
            }
        }
        std::vector<GlbRenderState::PendingTexOverride> tex_ops;
        {
            std::lock_guard<std::mutex> plk(st.pending_mtx);
            if (!st.pending_tex_overrides.empty()) {
                tex_ops.swap(st.pending_tex_overrides);
            }
        }
        if (!tex_ops.empty()) {
            GLint prev_active_t = 0, prev_tex_t = 0, prev_unpack_t = 4;
            glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active_t);
            glActiveTexture(GL_TEXTURE0);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex_t);
            glGetIntegerv(GL_UNPACK_ALIGNMENT, &prev_unpack_t);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            for (const auto& op : tex_ops) {
                auto git = st.gpu_models.find(op.model_key);
                if (git == st.gpu_models.end()) continue;
                GLuint new_tid = 0;
                if (!op.reset && !op.rgba.empty() && op.width > 0 && op.height > 0) {
                    glGenTextures(1, &new_tid);
                    glBindTexture(GL_TEXTURE_2D, new_tid);
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, op.width, op.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, op.rgba.data());
                    glGenerateMipmap(GL_TEXTURE_2D);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
                }
                for (size_t pi = 0; pi < git->second.primitives.size(); ++pi) {
                    if (op.material_index >= 0 && static_cast<int>(pi) != op.material_index) continue;
                    auto& gp = git->second.primitives[pi];
                    if (op.reset) {
                        if (gp.tex_id != 0 && gp.tex_id != gp.orig_tex_id) {
                            glDeleteTextures(1, &gp.tex_id);
                        }
                        gp.tex_id = gp.orig_tex_id;
                    } else if (new_tid != 0) {
                        gp.tex_id = new_tid;
                    }
                }
            }
            glPixelStorei(GL_UNPACK_ALIGNMENT, prev_unpack_t);
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_tex_t));
            glActiveTexture(static_cast<GLenum>(prev_active_t));
        }
    }
    bakeGlbHeightmapIfNeeded(items, anchor, world_yaw_rad);

    float mv[16], proj[16], vp[16];
    for (int i = 0; i < 16; ++i) {
        mv[i] = static_cast<float>(gGLModelView[i]);
        proj[i] = static_cast<float>(gGLProjection[i]);
    }
    mat4Mul(proj, mv, vp);

    if (ensureGlbShader()) {
        gGL.flush();
        GLint prev_prog = 0;
        GLint prev_vao = 0;
        GLint prev_array_buf = 0;
        GLint prev_elem_buf = 0;
        GLint prev_active = 0;
        GLint prev_tex = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_array_buf);
        glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prev_elem_buf);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);

        LLGLDepthTest depth_test(GL_TRUE, GL_TRUE, GL_LEQUAL);
        GLboolean prev_cull_face = glIsEnabled(GL_CULL_FACE);
        glDisable(GL_CULL_FACE);
        gGL.setColorMask(true, false);

        // Group instances by model_key so hundreds of trees/shrubs/rocks draw in ~12 instanced calls
        std::unordered_map<std::string, std::vector<GlbInstanceData>> batches;
        int season_mode = 0;
        float season_strength = 1.00f;
        float wind_strength = 0.60f;
        float foliage_scale = 1.00f;
        float water_level_z = -1e5f;
        float sun_dir[3] = {0.45f, 0.35f, 0.82f};
        {
            std::lock_guard<std::mutex> plk(st.pending_mtx);
            season_mode = st.season_mode;
            season_strength = st.season_strength;
            wind_strength = st.wind_strength;
            foliage_scale = st.foliage_scale;
            water_level_z = st.water_level_z;
            std::memcpy(sun_dir, st.sun_dir, sizeof(sun_dir));
        }

        for (size_t idx = 0; idx < items.size(); ++idx) {
            const auto& item = items[idx];
            if (item.model_key.empty()) continue;

            std::array<float, 3> wpos = {
                anchor[0] + (item.position[0] * cos_wy - item.position[1] * sin_wy),
                anchor[1] + (item.position[0] * sin_wy + item.position[1] * cos_wy),
                anchor[2] + item.position[2]
            };
            std::array<float, 3> wrot = {
                item.rotation_deg[0],
                item.rotation_deg[1],
                item.rotation_deg[2] + world_yaw_deg
            };
            std::array<float, 3> eff_scale = item.scale;
            if (auto git = st.gpu_models.find(item.model_key); git != st.gpu_models.end() && git->second.has_foliage) {
                eff_scale[0] *= foliage_scale;
                eff_scale[1] *= foliage_scale;
                eff_scale[2] *= foliage_scale;
            }
            GlbInstanceData inst;
            buildTransformMatrix(wpos, wrot, eff_scale, inst.model);
            // Per-tree organic color variation + optional randomized seasonal color palette
            float r = hashPosSeed(item.position[0], item.position[1]);
            float v = 0.84f + r * 0.30f;
            inst.tint[0] = v; inst.tint[1] = v; inst.tint[2] = v;
            int color_seed = 0;
            {
                std::lock_guard<std::mutex> lk(st.pending_mtx);
                color_seed = st.season_color_seed;
            }
            auto git_tint = st.gpu_models.find(item.model_key);
            const bool is_tree_inst = (git_tint != st.gpu_models.end() && (git_tint->second.has_foliage || git_tint->second.is_plant));
            if (is_tree_inst && (color_seed > 0 || season_mode == 2)) {
                const float h = hashPosSeed(
                    item.position[0] + static_cast<float>(color_seed) * 17.31f,
                    item.position[1] + static_cast<float>(color_seed) * 31.73f);
                // Curated multi-hue palettes per season (when color_seed > 0, full rich randomization across every tree)
                static const float kAutumnPal[6][3] = {
                    {1.45f, 1.05f, 0.38f}, // Golden yellow
                    {1.52f, 0.72f, 0.30f}, // Maple orange-red
                    {1.40f, 0.48f, 0.32f}, // Deep crimson russet
                    {1.22f, 1.12f, 0.45f}, // Warm olive-gold
                    {1.55f, 0.92f, 0.42f}, // Sunlit amber
                    {0.82f, 1.12f, 0.58f}, // Late-autumn moss green accent
                };
                static const float kSpringPal[6][3] = {
                    {0.85f, 1.28f, 0.62f}, // Fresh lime
                    {1.42f, 0.92f, 1.08f}, // Sakura blossom pink
                    {0.72f, 1.22f, 0.82f}, // Mint emerald
                    {1.28f, 1.22f, 0.68f}, // Soft sunlit sprout
                    {1.45f, 1.06f, 0.88f}, // Peach blossom
                    {0.78f, 1.18f, 0.68f}, // Tender spring green
                };
                static const float kSummerPal[6][3] = {
                    {0.76f, 1.20f, 0.72f}, // Lush emerald
                    {0.92f, 1.16f, 0.62f}, // Sunlit olive
                    {0.68f, 1.12f, 0.86f}, // Deep pine teal
                    {0.88f, 1.24f, 0.74f}, // Vibrant canopy
                    {1.02f, 1.14f, 0.66f}, // Warm sunlit leaf
                    {0.74f, 1.08f, 0.74f}, // Forest shade
                };
                static const float kWinterPal[6][3] = {
                    {1.10f, 1.18f, 1.30f}, // Frosted ice-blue
                    {1.22f, 1.22f, 1.24f}, // Snow silver
                    {1.18f, 0.98f, 0.76f}, // Dry winter ochre
                    {0.86f, 1.06f, 1.12f}, // Frosted pine
                    {1.28f, 1.18f, 1.08f}, // Pale birch frost
                    {0.96f, 1.04f, 1.16f}, // Cool twilight frost
                };
                const float (*pal)[3] = (season_mode == 0) ? kSpringPal
                                      : (season_mode == 1) ? kSummerPal
                                      : (season_mode == 3) ? kWinterPal
                                                           : kAutumnPal;
                const float fidx = h * 5.999f;
                const int i0 = std::clamp(static_cast<int>(fidx), 0, 5);
                const int i1 = (i0 + 1) % 6;
                const float frac = fidx - static_cast<float>(i0);
                const float blend = (color_seed > 0) ? season_strength : (season_strength * 0.45f);
                for (int c = 0; c < 3; ++c) {
                    const float target = pal[i0][c] * (1.0f - frac) + pal[i1][c] * frac;
                    inst.tint[c] = v * (1.0f + (target - 1.0f) * blend);
                }
            }
            batches[item.model_key].push_back(inst);
        }

        static const auto s_glb_t0 = std::chrono::steady_clock::now();
        const float glb_time_sec = std::chrono::duration<float>(std::chrono::steady_clock::now() - s_glb_t0).count();

        glUseProgram(st.program);
        glUniformMatrix4fv(st.u_vp, 1, GL_FALSE, vp);
        glUniform1f(st.u_time, glb_time_sec);
        glUniform1f(st.u_wind_strength, wind_strength);
        glUniform1i(st.u_season_mode, season_mode);
        glUniform1f(st.u_season_strength, season_strength);
        glUniform1f(st.u_water_z, water_level_z);
        glUniform1f(st.u_clip_water_z, -1e6f);
        glUniform3f(st.u_cam_pos, camera_pos[0], camera_pos[1], camera_pos[2]);
        float rain_wet = 0.0f;
        float haze_den = 0.0f;
        float haze_col[3] = {0.42f, 0.62f, 0.78f};
        GLuint ext_refl = 0;
        int ext_w = 0, ext_h = 0;
        int pt_count = 0;
        float pt_pos_rad[GlbRenderState::kMaxPointLights * 4] = {};
        float pt_col_fall[GlbRenderState::kMaxPointLights * 4] = {};
        {
            std::lock_guard<std::mutex> plk(st.pending_mtx);
            rain_wet = st.rain_wetness;
            haze_den = st.haze_density;
            haze_col[0] = st.haze_color[0];
            haze_col[1] = st.haze_color[1];
            haze_col[2] = st.haze_color[2];
            ext_refl = st.ext_planar_refl_tex;
            ext_w = st.ext_planar_vp_w;
            ext_h = st.ext_planar_vp_h;
            pt_count = st.point_light_count;
            if (pt_count > 0) {
                std::memcpy(pt_pos_rad, st.point_light_pos_rad, static_cast<size_t>(pt_count) * 4 * sizeof(float));
                std::memcpy(pt_col_fall, st.point_light_col_fall, static_cast<size_t>(pt_count) * 4 * sizeof(float));
            }
        }
        glUniform1f(st.u_rain_wetness, rain_wet);
        if (st.u_haze_density >= 0) glUniform1f(st.u_haze_density, haze_den);
        if (st.u_haze_color >= 0) glUniform3f(st.u_haze_color, haze_col[0], haze_col[1], haze_col[2]);
        glUniform1f(st.u_time_fs, glb_time_sec);
        glUniform1i(st.u_light_count, pt_count);
        if (pt_count > 0) {
            glUniform4fv(st.u_light_pos_rad, pt_count, pt_pos_rad);
            glUniform4fv(st.u_light_col_fall, pt_count, pt_col_fall);
        }
        if (ext_refl != 0 && ext_w > 0 && ext_h > 0 && rain_wet > 0.01f) {
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, ext_refl);
            glUniform1i(st.u_planar_refl, 1);
            glUniform1i(st.u_has_planar_refl, 1);
            glUniform2f(st.u_viewport_size, static_cast<float>(ext_w), static_cast<float>(ext_h));
            glActiveTexture(GL_TEXTURE0);
        } else {
            glUniform1i(st.u_has_planar_refl, 0);
            glUniform2f(st.u_viewport_size, 1.0f, 1.0f);
        }
        glUniform3fv(st.u_sun_dir, 1, sun_dir);

        for (auto& [model_key, inst_list] : batches) {
            if (inst_list.empty()) continue;
            auto it = st.gpu_models.find(model_key);
            if (it == st.gpu_models.end()) continue;

            glUniform1i(st.u_is_plant, it->second.is_plant ? 1 : 0);

            // Upload batch instance buffer once per model_key
            glBindBuffer(GL_ARRAY_BUFFER, st.inst_vbo);
            if (inst_list.size() > st.inst_vbo_cap) {
                st.inst_vbo_cap = std::max(inst_list.size(), st.inst_vbo_cap * 2 + 64);
                glBufferData(GL_ARRAY_BUFFER, st.inst_vbo_cap * sizeof(GlbInstanceData), nullptr, GL_STREAM_DRAW);
            }
            glBufferSubData(GL_ARRAY_BUFFER, 0, inst_list.size() * sizeof(GlbInstanceData), inst_list.data());

            for (const auto& gp : it->second.primitives) {
                glUniform4fv(st.u_base_color, 1, gp.base_color);
                glUniform1i(st.u_foliage_kind, gp.foliage_kind);
                const bool is_tree_foliage = (gp.foliage_kind >= 1 && gp.foliage_kind <= 3);
                glUniform1i(st.u_is_foliage_vs, is_tree_foliage ? 1 : 0);

                float cutoff = gp.alpha_cutoff;
                if (is_tree_foliage) {
                    SeasonFoliagePalette pal;
                    getSeasonFoliageParams(season_mode, gp.foliage_kind, pal);
                    glUniform3fv(st.u_season_dark, 1, pal.dark);
                    glUniform3fv(st.u_season_light, 1, pal.light);
                    glUniform1f(st.u_snow_dust, st.weather_snow);
                    if (gp.foliage_kind == 3 && cutoff > 0.0f) {
                        cutoff = gp.alpha_cutoff + (pal.bl_alpha_cutoff - gp.alpha_cutoff) * season_strength;
                    }
                } else {
                    glUniform1f(st.u_snow_dust, st.weather_snow);
                }
                glUniform1f(st.u_alpha_cutoff, cutoff);

                if (gp.double_sided) glDisable(GL_CULL_FACE);
                else if (prev_cull_face) glEnable(GL_CULL_FACE);

                if (gp.tex_id) {
                    glActiveTexture(GL_TEXTURE0);
                    glBindTexture(GL_TEXTURE_2D, gp.tex_id);
                    glUniform1i(st.u_tex, 0);
                    glUniform1i(st.u_has_tex, 1);
                } else {
                    glUniform1i(st.u_has_tex, 0);
                }
                glBindVertexArray(gp.vao);
                glDrawElementsInstanced(GL_TRIANGLES, gp.index_count, GL_UNSIGNED_INT, nullptr, static_cast<GLsizei>(inst_list.size()));
            }
        }
        if (prev_cull_face) glEnable(GL_CULL_FACE);
        else glDisable(GL_CULL_FACE);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_tex));
        glActiveTexture(static_cast<GLenum>(prev_active));
        glBindVertexArray(static_cast<GLuint>(prev_vao));
        glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prev_array_buf));
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(prev_elem_buf));
        glUseProgram(static_cast<GLuint>(prev_prog));
        renderDynamicGrassPass(camera_pos, anchor, world_yaw_rad, items, vp);
        renderSnowFootprintsPass(std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count());
        gGL.setColorMask(true, true);
    }

    bool any_boxes = false;
    for (size_t idx = 0; idx < items.size(); ++idx) {
        if (static_cast<int>(idx) == sel || items[idx].model_key.empty()) {
            any_boxes = true;
            break;
        }
    }
    if (!any_boxes) return;

    gGL.setColorMask(true, false);
    gUIProgram.bind();
    if (LLViewerFetchedTexture::sWhiteImagep.notNull()) {
        gGL.getTexUnit(0)->bind(LLViewerFetchedTexture::sWhiteImagep, true);
    }

    // Draw placeholder markers + selection highlight box using immediate gGL lines
    for (size_t idx = 0; idx < items.size(); ++idx) {
        const auto& item = items[idx];
        const bool is_sel = (static_cast<int>(idx) == sel);
        const bool is_placeholder = item.model_key.empty();
        if (!is_sel && !is_placeholder) continue;

        float cx = anchor[0] + (item.position[0] * cos_wy - item.position[1] * sin_wy);
        float cy = anchor[1] + (item.position[0] * sin_wy + item.position[1] * cos_wy);
        float cz = anchor[2] + item.position[2];

        float bmin[3] = {-0.6f, -0.6f, 0.0f};
        float bmax[3] = {0.6f, 0.6f, 1.8f};
        if (!is_placeholder) {
            auto it = st.gpu_models.find(item.model_key);
            if (it != st.gpu_models.end()) {
                for (int k = 0; k < 3; ++k) {
                    bmin[k] = it->second.bbox_min[k] * item.scale[k];
                    bmax[k] = it->second.bbox_max[k] * item.scale[k];
                }
            }
        }

        if (is_sel) gGL.color4f(0.1f, 0.95f, 1.0f, 1.0f);
        else if (item.kind == "tree") gGL.color4f(0.2f, 0.85f, 0.25f, 1.0f);
        else if (item.kind == "pier") gGL.color4f(0.85f, 0.62f, 0.25f, 1.0f);
        else if (item.kind == "boat") gGL.color4f(0.95f, 0.95f, 0.95f, 1.0f);
        else gGL.color4f(0.65f, 0.65f, 0.70f, 1.0f);

        float x0 = cx + bmin[0], x1 = cx + bmax[0];
        float y0 = cy + bmin[1], y1 = cy + bmax[1];
        float z0 = cz + bmin[2], z1 = cz + bmax[2];

        gGL.begin(LLRender::LINES);
        // Bottom
        gGL.vertex3f(x0,y0,z0); gGL.vertex3f(x1,y0,z0);
        gGL.vertex3f(x1,y0,z0); gGL.vertex3f(x1,y1,z0);
        gGL.vertex3f(x1,y1,z0); gGL.vertex3f(x0,y1,z0);
        gGL.vertex3f(x0,y1,z0); gGL.vertex3f(x0,y0,z0);
        // Top
        gGL.vertex3f(x0,y0,z1); gGL.vertex3f(x1,y0,z1);
        gGL.vertex3f(x1,y0,z1); gGL.vertex3f(x1,y1,z1);
        gGL.vertex3f(x1,y1,z1); gGL.vertex3f(x0,y1,z1);
        gGL.vertex3f(x0,y1,z1); gGL.vertex3f(x0,y0,z1);
        // Pillars
        gGL.vertex3f(x0,y0,z0); gGL.vertex3f(x0,y0,z1);
        gGL.vertex3f(x1,y0,z0); gGL.vertex3f(x1,y0,z1);
        gGL.vertex3f(x1,y1,z0); gGL.vertex3f(x1,y1,z1);
        gGL.vertex3f(x0,y1,z0); gGL.vertex3f(x0,y1,z1);
        gGL.end();
    }
    gGL.flush();

    // Draw 3D X/Y/Z translation gizmo on selected item when Edit/Gizmo is active
    if (gizmo_visible_ && sel >= 0 && sel < static_cast<int>(items.size())) {
        const auto& item = items[sel];
        float cx = anchor[0] + (item.position[0] * cos_wy - item.position[1] * sin_wy);
        float cy = anchor[1] + (item.position[0] * sin_wy + item.position[1] * cos_wy);
        float cz = anchor[2] + item.position[2];
        float bmin_z = 0.0f, bmax_z = 1.8f;
        if (!item.model_key.empty()) {
            auto it = st.gpu_models.find(item.model_key);
            if (it != st.gpu_models.end()) {
                bmin_z = it->second.bbox_min[2] * item.scale[2];
                bmax_z = it->second.bbox_max[2] * item.scale[2];
            }
        }
        cz += 0.5f * (bmin_z + bmax_z);
        const float dx = camera_pos[0] - cx;
        const float dy = camera_pos[1] - cy;
        const float dz = camera_pos[2] - cz;
        const float cam_dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        const float L = std::clamp(cam_dist * 0.14f, 0.8f, 6.0f);
        const float head = L * 0.18f;
        const float side = L * 0.07f;

        GLboolean prev_depth = glIsEnabled(GL_DEPTH_TEST);
        glDisable(GL_DEPTH_TEST);

        gGL.begin(LLRender::LINES);
        if (gizmo_mode_ == GizmoMode::Rotate) {
            // 3D Rotation rings: Red = X (YZ plane), Green = Y (XZ plane), Blue = Z (XY plane)
            const float R = L * 0.85f;
            constexpr int kSegs = 36;
            const float kTwoPi = 6.28318530718f;
            for (int axis = 0; axis < 3; ++axis) {
                if (active_gizmo_axis_ == axis) gGL.color4f(1.0f, 1.0f, 0.1f, 1.0f);
                else if (axis == 0) gGL.color4f(1.0f, 0.18f, 0.18f, 1.0f);
                else if (axis == 1) gGL.color4f(0.18f, 1.0f, 0.25f, 1.0f);
                else gGL.color4f(0.22f, 0.55f, 1.0f, 1.0f);
                for (int s = 0; s < kSegs; ++s) {
                    const float a0 = kTwoPi * s / kSegs;
                    const float a1 = kTwoPi * (s + 1) / kSegs;
                    const float c0 = std::cos(a0) * R, s0 = std::sin(a0) * R;
                    const float c1 = std::cos(a1) * R, s1 = std::sin(a1) * R;
                    if (axis == 0) {
                        gGL.vertex3f(cx, cy + c0, cz + s0); gGL.vertex3f(cx, cy + c1, cz + s1);
                    } else if (axis == 1) {
                        gGL.vertex3f(cx + c0, cy, cz + s0); gGL.vertex3f(cx + c1, cy, cz + s1);
                    } else {
                        gGL.vertex3f(cx + c0, cy + s0, cz); gGL.vertex3f(cx + c1, cy + s1, cz);
                    }
                }
            }
        } else if (gizmo_mode_ == GizmoMode::Scale) {
            // 3D Scale handles: X/Y/Z bars with wireframe cube tips
            const float cs = L * 0.11f;
            auto drawCube = [&](float x, float y, float z) {
                gGL.vertex3f(x-cs,y-cs,z-cs); gGL.vertex3f(x+cs,y-cs,z-cs);
                gGL.vertex3f(x+cs,y-cs,z-cs); gGL.vertex3f(x+cs,y+cs,z-cs);
                gGL.vertex3f(x+cs,y+cs,z-cs); gGL.vertex3f(x-cs,y+cs,z-cs);
                gGL.vertex3f(x-cs,y+cs,z-cs); gGL.vertex3f(x-cs,y-cs,z-cs);
                gGL.vertex3f(x-cs,y-cs,z+cs); gGL.vertex3f(x+cs,y-cs,z+cs);
                gGL.vertex3f(x+cs,y-cs,z+cs); gGL.vertex3f(x+cs,y+cs,z+cs);
                gGL.vertex3f(x+cs,y+cs,z+cs); gGL.vertex3f(x-cs,y+cs,z+cs);
                gGL.vertex3f(x-cs,y+cs,z+cs); gGL.vertex3f(x-cs,y-cs,z+cs);
                gGL.vertex3f(x-cs,y-cs,z-cs); gGL.vertex3f(x-cs,y-cs,z+cs);
                gGL.vertex3f(x+cs,y-cs,z-cs); gGL.vertex3f(x+cs,y-cs,z+cs);
                gGL.vertex3f(x+cs,y+cs,z-cs); gGL.vertex3f(x+cs,y+cs,z+cs);
                gGL.vertex3f(x-cs,y+cs,z-cs); gGL.vertex3f(x-cs,y+cs,z+cs);
            };
            if (active_gizmo_axis_ == 0) gGL.color4f(1.0f, 1.0f, 0.1f, 1.0f);
            else gGL.color4f(1.0f, 0.18f, 0.18f, 1.0f);
            gGL.vertex3f(cx, cy, cz); gGL.vertex3f(cx + L, cy, cz);
            drawCube(cx + L, cy, cz);

            if (active_gizmo_axis_ == 1) gGL.color4f(1.0f, 1.0f, 0.1f, 1.0f);
            else gGL.color4f(0.18f, 1.0f, 0.25f, 1.0f);
            gGL.vertex3f(cx, cy, cz); gGL.vertex3f(cx, cy + L, cz);
            drawCube(cx, cy + L, cz);

            if (active_gizmo_axis_ == 2) gGL.color4f(1.0f, 1.0f, 0.1f, 1.0f);
            else gGL.color4f(0.22f, 0.55f, 1.0f, 1.0f);
            gGL.vertex3f(cx, cy, cz); gGL.vertex3f(cx, cy, cz + L);
            drawCube(cx, cy, cz + L);
        } else {
            // Move mode: X/Y/Z arrows
            if (active_gizmo_axis_ == 0) gGL.color4f(1.0f, 1.0f, 0.1f, 1.0f);
            else gGL.color4f(1.0f, 0.18f, 0.18f, 1.0f);
            gGL.vertex3f(cx, cy, cz); gGL.vertex3f(cx + L, cy, cz);
            gGL.vertex3f(cx + L, cy, cz); gGL.vertex3f(cx + L - head, cy + side, cz);
            gGL.vertex3f(cx + L, cy, cz); gGL.vertex3f(cx + L - head, cy - side, cz);
            gGL.vertex3f(cx + L, cy, cz); gGL.vertex3f(cx + L - head, cy, cz + side);
            gGL.vertex3f(cx + L, cy, cz); gGL.vertex3f(cx + L - head, cy, cz - side);

            if (active_gizmo_axis_ == 1) gGL.color4f(1.0f, 1.0f, 0.1f, 1.0f);
            else gGL.color4f(0.18f, 1.0f, 0.25f, 1.0f);
            gGL.vertex3f(cx, cy, cz); gGL.vertex3f(cx, cy + L, cz);
            gGL.vertex3f(cx, cy + L, cz); gGL.vertex3f(cx + side, cy + L - head, cz);
            gGL.vertex3f(cx, cy + L, cz); gGL.vertex3f(cx - side, cy + L - head, cz);
            gGL.vertex3f(cx, cy + L, cz); gGL.vertex3f(cx, cy + L - head, cz + side);
            gGL.vertex3f(cx, cy + L, cz); gGL.vertex3f(cx, cy + L - head, cz - side);

            if (active_gizmo_axis_ == 2) gGL.color4f(1.0f, 1.0f, 0.1f, 1.0f);
            else gGL.color4f(0.22f, 0.55f, 1.0f, 1.0f);
            gGL.vertex3f(cx, cy, cz); gGL.vertex3f(cx, cy, cz + L);
            gGL.vertex3f(cx, cy, cz + L); gGL.vertex3f(cx + side, cy, cz + L - head);
            gGL.vertex3f(cx, cy, cz + L); gGL.vertex3f(cx - side, cy, cz + L - head);
            gGL.vertex3f(cx, cy, cz + L); gGL.vertex3f(cx, cy + side, cz + L - head);
            gGL.vertex3f(cx, cy, cz + L); gGL.vertex3f(cx, cy - side, cz + L - head);
        }
        gGL.end();
        gGL.flush();

        if (prev_depth) glEnable(GL_DEPTH_TEST);
    }

    // Draw golden 3D Root Point crosshair & vertical beacon when Scene Builder is open
    if (root_marker_visible_) {
        const float rx = anchor[0];
        const float ry = anchor[1];
        const float rz = anchor[2];
        const float arm = 3.5f;
        const float pole = 8.0f;
        GLboolean prev_depth = glIsEnabled(GL_DEPTH_TEST);
        glDisable(GL_DEPTH_TEST);
        gGL.begin(LLRender::LINES);
        // Golden horizontal cross at scene root (X, Y) on baseline Z
        gGL.color4f(1.0f, 0.82f, 0.12f, 1.0f);
        gGL.vertex3f(rx - arm, ry, rz); gGL.vertex3f(rx + arm, ry, rz);
        gGL.vertex3f(rx, ry - arm, rz); gGL.vertex3f(rx, ry + arm, rz);
        // Diamond ring around root center
        const float r = 1.6f;
        gGL.vertex3f(rx - r, ry, rz); gGL.vertex3f(rx, ry + r, rz);
        gGL.vertex3f(rx, ry + r, rz); gGL.vertex3f(rx + r, ry, rz);
        gGL.vertex3f(rx + r, ry, rz); gGL.vertex3f(rx, ry - r, rz);
        gGL.vertex3f(rx, ry - r, rz); gGL.vertex3f(rx - r, ry, rz);
        // Vertical beacon pole
        gGL.color4f(1.0f, 0.94f, 0.45f, 1.0f);
        gGL.vertex3f(rx, ry, rz); gGL.vertex3f(rx, ry, rz + pole);
        gGL.end();
        gGL.flush();
        if (prev_depth) glEnable(GL_DEPTH_TEST);
    }

    gUIProgram.unbind();
    gGL.setColorMask(true, true);
}

void releaseInRealmPlanarReflectionFbo() {
    auto& st = glbState();
    if (st.refl_color_tex) { glDeleteTextures(1, &st.refl_color_tex); st.refl_color_tex = 0; }
    if (st.refl_depth_rbo) { glDeleteRenderbuffers(1, &st.refl_depth_rbo); st.refl_depth_rbo = 0; }
    if (st.refl_fbo) { glDeleteFramebuffers(1, &st.refl_fbo); st.refl_fbo = 0; }
    st.refl_w = 0;
    st.refl_h = 0;
}

unsigned int InRealmSceneBuilder::renderPlanarReflection(
    const std::array<float, 3>& camera_pos,
    float water_z,
    int& out_vp_w,
    int& out_vp_h)
{
    out_vp_w = 0;
    out_vp_h = 0;

    // Only reflect when camera is above the water surface
    if (camera_pos[2] < water_z - 0.25f) {
        return 0;
    }

    std::vector<SceneBuilderItem> items;
    std::array<float, 3> anchor;
    float world_yaw_rad = 0.0f;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (items_.empty()) {
            return 0;
        }
        items = items_;
        anchor = anchor_pos_;
        world_yaw_rad = world_yaw_rad_;
    }

    auto& st = glbState();
    if (!ensureGlbShader()) {
        return 0;
    }

    GLint main_vp[4] = {0, 0, 0, 0};
    glGetIntegerv(GL_VIEWPORT, main_vp);
    if (main_vp[2] < 16 || main_vp[3] < 16) {
        return 0;
    }
    out_vp_w = main_vp[2];
    out_vp_h = main_vp[3];

    const int target_w = std::clamp(main_vp[2] / 2, 320, 1280);
    const int target_h = std::clamp(main_vp[3] / 2, 180, 720);

    // Save SL GL state completely before rendering to offscreen reflection FBO
    gGL.flush();
    GLint prev_fbo = 0;
    GLint prev_prog = 0;
    GLint prev_vao = 0;
    GLint prev_array_buf = 0;
    GLint prev_elem_buf = 0;
    GLint prev_active = 0;
    GLint prev_tex = 0;
    GLboolean prev_cull_face = glIsEnabled(GL_CULL_FACE);
    GLboolean prev_depth_test = glIsEnabled(GL_DEPTH_TEST);
    GLboolean prev_blend = glIsEnabled(GL_BLEND);
    GLboolean prev_scissor = glIsEnabled(GL_SCISSOR_TEST);
    GLboolean prev_depth_mask = GL_TRUE;
    GLboolean prev_color_mask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
    GLfloat prev_clear_color[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_array_buf);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prev_elem_buf);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &prev_depth_mask);
    glGetBooleanv(GL_COLOR_WRITEMASK, prev_color_mask);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, prev_clear_color);

    // Lazy-create or resize half-res RGBA16F linear HDR planar reflection FBO
    if (st.refl_fbo == 0 || st.refl_w != target_w || st.refl_h != target_h) {
        if (st.refl_color_tex) { glDeleteTextures(1, &st.refl_color_tex); st.refl_color_tex = 0; }
        if (st.refl_depth_rbo) { glDeleteRenderbuffers(1, &st.refl_depth_rbo); st.refl_depth_rbo = 0; }
        if (st.refl_fbo) { glDeleteFramebuffers(1, &st.refl_fbo); st.refl_fbo = 0; }

        glGenFramebuffers(1, &st.refl_fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, st.refl_fbo);

        glGenTextures(1, &st.refl_color_tex);
        glBindTexture(GL_TEXTURE_2D, st.refl_color_tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, target_w, target_h, 0, GL_RGBA, GL_HALF_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, st.refl_color_tex, 0);

        glGenRenderbuffers(1, &st.refl_depth_rbo);
        glBindRenderbuffer(GL_RENDERBUFFER, st.refl_depth_rbo);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, target_w, target_h);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, st.refl_depth_rbo);

        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));
            glDeleteTextures(1, &st.refl_color_tex); st.refl_color_tex = 0;
            glDeleteRenderbuffers(1, &st.refl_depth_rbo); st.refl_depth_rbo = 0;
            glDeleteFramebuffers(1, &st.refl_fbo); st.refl_fbo = 0;
            st.refl_w = st.refl_h = 0;
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_tex));
            glActiveTexture(static_cast<GLenum>(prev_active));
            return 0;
        }
        st.refl_w = target_w;
        st.refl_h = target_h;
    }

    // Build mirrored VP matrix across horizontal plane Z = water_z:
    // P' = (x, y, 2 * water_z - z, 1) -> projects to exact screen UV of flat mirror reflection!
    float mv[16], proj[16], vp[16], refl_vp[16];
    for (int i = 0; i < 16; ++i) {
        mv[i] = static_cast<float>(gGLModelView[i]);
        proj[i] = static_cast<float>(gGLProjection[i]);
    }
    mat4Mul(proj, mv, vp);
    const float r_plane[16] = {
        1.0f, 0.0f,  0.0f, 0.0f,
        0.0f, 1.0f,  0.0f, 0.0f,
        0.0f, 0.0f, -1.0f, 0.0f,
        0.0f, 0.0f,  2.0f * water_z, 1.0f
    };
    mat4Mul(vp, r_plane, refl_vp);

    int season_mode = 0;
    float season_strength = 1.0f;
    int color_seed = 0;
    float wind_strength = 0.6f;
    float foliage_scale = 1.0f;
    float sun_dir[3] = {0.45f, 0.35f, 0.82f};
    {
        std::lock_guard<std::mutex> lk(st.pending_mtx);
        season_mode = st.season_mode;
        season_strength = st.season_strength;
        color_seed = st.season_color_seed;
        wind_strength = st.wind_strength;
        foliage_scale = st.foliage_scale;
        sun_dir[0] = st.sun_dir[0];
        sun_dir[1] = st.sun_dir[1];
        sun_dir[2] = st.sun_dir[2];
    }

    const float cos_wy = std::cos(world_yaw_rad);
    const float sin_wy = std::sin(world_yaw_rad);
    const float world_yaw_deg = world_yaw_rad * (180.0f / 3.14159265358979323846f);

    std::unordered_map<std::string, std::vector<GlbInstanceData>> batches;
    for (const auto& item : items) {
        if (item.model_key.empty()) continue;
        auto git = st.gpu_models.find(item.model_key);
        if (git == st.gpu_models.end()) continue;

        std::array<float, 3> wpos = {
            anchor[0] + (item.position[0] * cos_wy - item.position[1] * sin_wy),
            anchor[1] + (item.position[0] * sin_wy + item.position[1] * cos_wy),
            anchor[2] + item.position[2]
        };
        std::array<float, 3> wrot = {
            item.rotation_deg[0],
            item.rotation_deg[1],
            item.rotation_deg[2] + world_yaw_deg
        };
        std::array<float, 3> eff_scale = item.scale;
        if (git->second.has_foliage) {
            eff_scale[0] *= foliage_scale;
            eff_scale[1] *= foliage_scale;
            eff_scale[2] *= foliage_scale;
        }
        GlbInstanceData inst;
        buildTransformMatrix(wpos, wrot, eff_scale, inst.model);
        float r = hashPosSeed(item.position[0], item.position[1]);
        float v = 0.84f + r * 0.30f;
        inst.tint[0] = v; inst.tint[1] = v; inst.tint[2] = v;
        if ((git->second.has_foliage || git->second.is_plant) && (color_seed > 0 || season_mode == 2)) {
            const float h = hashPosSeed(
                item.position[0] + static_cast<float>(color_seed) * 17.31f,
                item.position[1] + static_cast<float>(color_seed) * 31.73f);
            static const float kAutumnPal[6][3] = {
                {1.45f, 1.05f, 0.38f}, {1.52f, 0.72f, 0.30f}, {1.40f, 0.48f, 0.32f},
                {1.22f, 1.12f, 0.45f}, {1.55f, 0.92f, 0.42f}, {0.82f, 1.12f, 0.58f},
            };
            static const float kSpringPal[6][3] = {
                {0.85f, 1.28f, 0.62f}, {1.42f, 0.92f, 1.08f}, {0.72f, 1.22f, 0.82f},
                {1.28f, 1.22f, 0.68f}, {1.45f, 1.06f, 0.88f}, {0.78f, 1.18f, 0.68f},
            };
            static const float kSummerPal[6][3] = {
                {0.76f, 1.20f, 0.72f}, {0.92f, 1.16f, 0.62f}, {0.68f, 1.12f, 0.86f},
                {0.88f, 1.24f, 0.74f}, {1.02f, 1.14f, 0.66f}, {0.74f, 1.08f, 0.74f},
            };
            static const float kWinterPal[6][3] = {
                {1.10f, 1.18f, 1.30f}, {1.22f, 1.22f, 1.24f}, {1.18f, 0.98f, 0.76f},
                {0.86f, 1.06f, 1.12f}, {1.28f, 1.18f, 1.08f}, {0.96f, 1.04f, 1.16f},
            };
            const float (*pal)[3] = (season_mode == 0) ? kSpringPal
                                  : (season_mode == 1) ? kSummerPal
                                  : (season_mode == 3) ? kWinterPal
                                                       : kAutumnPal;
            const float fidx = h * 5.999f;
            const int i0 = std::clamp(static_cast<int>(fidx), 0, 5);
            const int i1 = (i0 + 1) % 6;
            const float frac = fidx - static_cast<float>(i0);
            const float blend = (color_seed > 0) ? season_strength : (season_strength * 0.45f);
            for (int c = 0; c < 3; ++c) {
                const float target = pal[i0][c] * (1.0f - frac) + pal[i1][c] * frac;
                inst.tint[c] = v * (1.0f + (target - 1.0f) * blend);
            }
        }
        batches[item.model_key].push_back(inst);
    }

    glBindFramebuffer(GL_FRAMEBUFFER, st.refl_fbo);
    glViewport(0, 0, st.refl_w, st.refl_h);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    static const auto s_refl_t0 = std::chrono::steady_clock::now();
    const float glb_time_sec = std::chrono::duration<float>(std::chrono::steady_clock::now() - s_refl_t0).count();

    glUseProgram(st.program);
    glUniformMatrix4fv(st.u_vp, 1, GL_FALSE, refl_vp);
    glUniform1f(st.u_time, glb_time_sec);
    glUniform1f(st.u_wind_strength, wind_strength);
    glUniform1i(st.u_season_mode, season_mode);
    glUniform1f(st.u_season_strength, season_strength);
    glUniform1f(st.u_water_z, water_z);
    glUniform1f(st.u_clip_water_z, water_z - 0.15f);
    glUniform1f(st.u_rain_wetness, 0.0f);
    if (st.u_haze_density >= 0) glUniform1f(st.u_haze_density, 0.0f);
    glUniform1i(st.u_has_planar_refl, 0);
    glUniform2f(st.u_viewport_size, 1.0f, 1.0f);
    glUniform1f(st.u_time_fs, glb_time_sec);
    glUniform1i(st.u_light_count, 0);
    glUniform3f(st.u_cam_pos, camera_pos[0], camera_pos[1], camera_pos[2]);
    glUniform3fv(st.u_sun_dir, 1, sun_dir);

    for (auto& [model_key, inst_list] : batches) {
        if (inst_list.empty()) continue;
        auto it = st.gpu_models.find(model_key);
        if (it == st.gpu_models.end()) continue;

        glUniform1i(st.u_is_plant, it->second.is_plant ? 1 : 0);

        glBindBuffer(GL_ARRAY_BUFFER, st.inst_vbo);
        if (inst_list.size() > st.inst_vbo_cap) {
            st.inst_vbo_cap = std::max(inst_list.size(), st.inst_vbo_cap * 2 + 64);
            glBufferData(GL_ARRAY_BUFFER, st.inst_vbo_cap * sizeof(GlbInstanceData), nullptr, GL_STREAM_DRAW);
        }
        glBufferSubData(GL_ARRAY_BUFFER, 0, inst_list.size() * sizeof(GlbInstanceData), inst_list.data());

        for (const auto& gp : it->second.primitives) {
            glUniform4fv(st.u_base_color, 1, gp.base_color);
            glUniform1i(st.u_foliage_kind, gp.foliage_kind);
            const bool is_tree_foliage = (gp.foliage_kind >= 1 && gp.foliage_kind <= 3);
            glUniform1i(st.u_is_foliage_vs, is_tree_foliage ? 1 : 0);

            float cutoff = gp.alpha_cutoff;
            if (is_tree_foliage) {
                SeasonFoliagePalette pal;
                getSeasonFoliageParams(season_mode, gp.foliage_kind, pal);
                glUniform3fv(st.u_season_dark, 1, pal.dark);
                glUniform3fv(st.u_season_light, 1, pal.light);
                glUniform1f(st.u_snow_dust, st.weather_snow);
                if (gp.foliage_kind == 3 && cutoff > 0.0f) {
                    cutoff = gp.alpha_cutoff + (pal.bl_alpha_cutoff - gp.alpha_cutoff) * season_strength;
                }
            } else {
                glUniform1f(st.u_snow_dust, st.weather_snow);
            }
            glUniform1f(st.u_alpha_cutoff, cutoff);

            if (gp.tex_id) {
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, gp.tex_id);
                glUniform1i(st.u_tex, 0);
                glUniform1i(st.u_has_tex, 1);
            } else {
                glUniform1i(st.u_has_tex, 0);
            }
            glBindVertexArray(gp.vao);
            glDrawElementsInstanced(GL_TRIANGLES, gp.index_count, GL_UNSIGNED_INT, nullptr, static_cast<GLsizei>(inst_list.size()));
        }
    }

    // Restore SL GL state completely
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));
    glViewport(main_vp[0], main_vp[1], main_vp[2], main_vp[3]);
    glClearColor(prev_clear_color[0], prev_clear_color[1], prev_clear_color[2], prev_clear_color[3]);
    glColorMask(prev_color_mask[0], prev_color_mask[1], prev_color_mask[2], prev_color_mask[3]);
    glDepthMask(prev_depth_mask);
    if (prev_depth_test) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    if (prev_blend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    if (prev_cull_face) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
    if (prev_scissor) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_tex));
    glActiveTexture(static_cast<GLenum>(prev_active));
    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prev_array_buf));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(prev_elem_buf));
    glUseProgram(static_cast<GLuint>(prev_prog));

    return static_cast<unsigned int>(st.refl_color_tex);
}

void InRealmSceneBuilder::setGizmoVisible(bool visible) {
    std::lock_guard<std::mutex> lock(mtx_);
    gizmo_visible_ = visible;
    if (!visible) active_gizmo_axis_ = -1;
}

bool InRealmSceneBuilder::isGizmoVisible() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return gizmo_visible_;
}

void InRealmSceneBuilder::setGizmoMode(GizmoMode mode) {
    std::lock_guard<std::mutex> lock(mtx_);
    gizmo_mode_ = mode;
}

InRealmSceneBuilder::GizmoMode InRealmSceneBuilder::gizmoMode() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return gizmo_mode_;
}

void InRealmSceneBuilder::setActiveGizmoAxis(int axis) {
    std::lock_guard<std::mutex> lock(mtx_);
    active_gizmo_axis_ = axis;
}

int InRealmSceneBuilder::activeGizmoAxis() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return active_gizmo_axis_;
}

std::array<float, 3> InRealmSceneBuilder::selectedWorldCenter() const {
    std::lock_guard<std::mutex> lock(mtx_);
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) {
        return anchor_pos_;
    }
    const auto& item = items_[selected_index_];
    const float cos_wy = std::cos(world_yaw_rad_);
    const float sin_wy = std::sin(world_yaw_rad_);
    float cx = anchor_pos_[0] + (item.position[0] * cos_wy - item.position[1] * sin_wy);
    float cy = anchor_pos_[1] + (item.position[0] * sin_wy + item.position[1] * cos_wy);
    float cz = anchor_pos_[2] + item.position[2];
    auto& st = glbState();
    auto it = st.gpu_models.find(item.model_key);
    if (it != st.gpu_models.end()) {
        cz += 0.5f * (it->second.bbox_min[2] + it->second.bbox_max[2]) * item.scale[2];
    } else {
        cz += 0.9f;
    }
    return {cx, cy, cz};
}

static bool isTerrainLikeSceneItem(
    const SceneBuilderItem& item,
    const float bmin[3],
    const float bmax[3],
    bool is_plant_gpu)
{
    if (is_plant_gpu) {
        return false;
    }
    std::string hay = item.name + " " + item.cloud_asset_path + " " + item.local_glb_path + " " + item.model_key;
    for (char& ch : hay) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    // Never skip plants, palms, reeds, trees, rocks, cliffs, or props even if their name contains "beach"/"island"/"shore"
    static const char* kClickableWords[] = {
        "palm", "coconut", "tree", "reed", "cattail", "grass", "bush", "shrub",
        "flower", "fern", "plant", "spruce", "larch", "pine", "birch", "maple",
        "rock", "stone", "boulder", "cliff", "crag", "log", "wood", "house",
        "hut", "villa", "dock", "bridge", "boat", "lamp", "chair", "table"
    };
    for (const char* w : kClickableWords) {
        if (hay.find(w) != std::string::npos) {
            return false;
        }
    }
    const float sx = std::fabs(bmax[0] - bmin[0]);
    const float sy = std::fabs(bmax[1] - bmin[1]);
    // Only skip genuine huge terrain/landscape canvases (>= 60m)
    if (std::max(sx, sy) >= 60.0f || (sx * sy) >= 3000.0f) {
        return true;
    }
    static const char* kTerrainWords[] = {
        "terrain", "heightmap", "landmass", "seafloor", "seabed",
        "lakebed", "riverbed", "landscape", "real dem"
    };
    for (const char* w : kTerrainWords) {
        if (hay.find(w) != std::string::npos) {
            return true;
        }
    }
    return false;
}

int InRealmSceneBuilder::pickItemByRay(
    const std::array<float, 3>& ray_origin,
    const std::array<float, 3>& ray_dir) const
{
    std::lock_guard<std::mutex> lock(mtx_);
    auto& st = glbState();

    const float cos_wy = std::cos(world_yaw_rad_);
    const float sin_wy = std::sin(world_yaw_rad_);
    int best_idx = -1;
    float best_t = 1e9f;
    float best_vol = 1e18f;
    bool best_outside = false;

    for (size_t idx = 0; idx < items_.size(); ++idx) {
        const auto& item = items_[idx];
        float bmin[3] = {-0.6f, -0.6f, 0.0f};
        float bmax[3] = {0.6f, 0.6f, 1.8f};
        bool is_plant_gpu = false;
        if (!item.model_key.empty()) {
            auto it = st.gpu_models.find(item.model_key);
            if (it != st.gpu_models.end()) {
                is_plant_gpu = it->second.is_plant || it->second.has_foliage;
                for (int k = 0; k < 3; ++k) {
                    bmin[k] = it->second.bbox_min[k] * item.scale[k];
                    bmax[k] = it->second.bbox_max[k] * item.scale[k];
                }
            }
        }
        // Automatically ignore huge terrain / heightmap canvases during viewport picking
        // so palms, reeds, rocks, cliffs & props standing on the terrain can always be clicked cleanly.
        if (isTerrainLikeSceneItem(item, bmin, bmax, is_plant_gpu)) {
            continue;
        }

        // Item world center
        const float wx = anchor_pos_[0] + (item.position[0] * cos_wy - item.position[1] * sin_wy);
        const float wy = anchor_pos_[1] + (item.position[0] * sin_wy + item.position[1] * cos_wy);
        const float wz = anchor_pos_[2] + item.position[2];

        // Transform ray into item local space using full inverse 3-axis rotation (Rz * Ry * Rx)^T
        constexpr float kDeg2Rad = 3.14159265358979323846f / 180.0f;
        const float total_yaw = world_yaw_rad_ + item.rotation_deg[2] * kDeg2Rad;
        const float pitch_r = item.rotation_deg[1] * kDeg2Rad;
        const float roll_r = item.rotation_deg[0] * kDeg2Rad;
        const float cy = std::cos(-total_yaw), sy = std::sin(-total_yaw);
        const float cp = std::cos(-pitch_r),   sp = std::sin(-pitch_r);
        const float cr = std::cos(-roll_r),    sr = std::sin(-roll_r);
        auto invRot = [&](float x, float y, float z, float out[3]) {
            // Undo Yaw (Z)
            const float x1 = x * cy - y * sy;
            const float y1 = x * sy + y * cy;
            const float z1 = z;
            // Undo Pitch (Y)
            const float x2 = x1 * cp + z1 * sp;
            const float y2 = y1;
            const float z2 = -x1 * sp + z1 * cp;
            // Undo Roll (X)
            out[0] = x2;
            out[1] = y2 * cr - z2 * sr;
            out[2] = y2 * sr + z2 * cr;
        };
        float lo[3], ld[3];
        invRot(ray_origin[0] - wx, ray_origin[1] - wy, ray_origin[2] - wz, lo);
        invRot(ray_dir[0], ray_dir[1], ray_dir[2], ld);

        float tmin = 0.0f;
        float tmax = 1e9f;
        bool hit = true;
        for (int k = 0; k < 3; ++k) {
            const float lo_b = std::min(bmin[k], bmax[k]);
            const float hi_b = std::max(bmin[k], bmax[k]);
            if (std::fabs(ld[k]) < 1e-6f) {
                if (lo[k] < lo_b || lo[k] > hi_b) { hit = false; break; }
            } else {
                float inv = 1.0f / ld[k];
                float t1 = (lo_b - lo[k]) * inv;
                float t2 = (hi_b - lo[k]) * inv;
                if (t1 > t2) std::swap(t1, t2);
                tmin = std::max(tmin, t1);
                tmax = std::min(tmax, t2);
                if (tmin > tmax) { hit = false; break; }
            }
        }
        if (hit && tmax >= 0.0f) {
            const bool outside = (tmin > 1e-4f);
            const float vol = std::max(0.001f,
                std::fabs(bmax[0] - bmin[0]) *
                std::fabs(bmax[1] - bmin[1]) *
                std::fabs(bmax[2] - bmin[2]));
            bool better = false;
            if (best_idx < 0) {
                better = true;
            } else if (outside && !best_outside) {
                // Prefer objects in front of the camera over a box enclosing the camera
                better = true;
            } else if (outside == best_outside) {
                if (outside) {
                    if (tmin < best_t - 0.15f) {
                        better = true;
                    } else if (std::fabs(tmin - best_t) <= 0.15f && vol < best_vol) {
                        better = true;
                    }
                } else if (vol < best_vol) {
                    better = true;
                }
            }
            if (better) {
                best_t = tmin;
                best_vol = vol;
                best_outside = outside;
                best_idx = static_cast<int>(idx);
            }
        }
    }
    return best_idx;
}

static float rayToSegmentDistance(
    const std::array<float, 3>& ro,
    const std::array<float, 3>& rd,
    const std::array<float, 3>& p0,
    const std::array<float, 3>& p1)
{
    const float ux = rd[0], uy = rd[1], uz = rd[2];
    const float vx = p1[0] - p0[0], vy = p1[1] - p0[1], vz = p1[2] - p0[2];
    const float wx = ro[0] - p0[0], wy = ro[1] - p0[1], wz = ro[2] - p0[2];
    const float a = ux * ux + uy * uy + uz * uz;
    const float b = ux * vx + uy * vy + uz * vz;
    const float c = vx * vx + vy * vy + vz * vz;
    const float d = ux * wx + uy * wy + uz * wz;
    const float e = vx * wx + vy * wy + vz * wz;
    const float denom = a * c - b * b;
    float sN, sD = denom;
    float tN, tD = denom;
    if (denom < 1e-6f) {
        sN = 0.0f; sD = 1.0f;
        tN = e; tD = c;
    } else {
        sN = (b * e - c * d);
        tN = (a * e - b * d);
        if (sN < 0.0f) { sN = 0.0f; tN = e; tD = c; }
    }
    if (tN < 0.0f) {
        tN = 0.0f;
        if (-d < 0.0f) sN = 0.0f;
        else { sN = -d; sD = a; }
    } else if (tN > tD) {
        tN = tD;
        if ((-d + b) < 0.0f) sN = 0.0f;
        else { sN = (-d + b); sD = a; }
    }
    const float sc = (std::fabs(sN) < 1e-6f) ? 0.0f : sN / sD;
    const float tc = (std::fabs(tN) < 1e-6f) ? 0.0f : tN / tD;
    const float dx = wx + sc * ux - tc * vx;
    const float dy = wy + sc * uy - tc * vy;
    const float dz = wz + sc * uz - tc * vz;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

int InRealmSceneBuilder::pickGizmoAxis(
    const std::array<float, 3>& ray_origin,
    const std::array<float, 3>& ray_dir,
    const std::array<float, 3>& camera_pos) const
{
    if (!isGizmoVisible()) return -1;
    const std::array<float, 3> c = selectedWorldCenter();
    const float dx = camera_pos[0] - c[0];
    const float dy = camera_pos[1] - c[1];
    const float dz = camera_pos[2] - c[2];
    const float cam_dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    const float L = std::clamp(cam_dist * 0.14f, 0.8f, 6.0f);
    GizmoMode mode = gizmoMode();

    if (mode == GizmoMode::Rotate) {
        // Pick against the 3 rotation rings (radius R = L * 0.85) in YZ (axis 0), XZ (axis 1), XY (axis 2)
        // Use generous hit band so rings are easy to grab from normal camera distances.
        const float R = L * 0.85f;
        const float band = R * 0.42f;
        int best_axis = -1;
        float best_err = band;
        for (int axis = 0; axis < 3; ++axis) {
            const float denom = ray_dir[axis];
            if (std::fabs(denom) < 1e-4f) continue;
            const float t = (c[axis] - ray_origin[axis]) / denom;
            if (t <= 0.0f) continue;
            const float px = ray_origin[0] + ray_dir[0] * t - c[0];
            const float py = ray_origin[1] + ray_dir[1] * t - c[1];
            const float pz = ray_origin[2] + ray_dir[2] * t - c[2];
            const float r = std::sqrt(px * px + py * py + pz * pz);
            const float err = std::fabs(r - R);
            if (err < best_err) {
                best_err = err;
                best_axis = axis;
            }
        }
        return best_axis;
    }

    // Generous hit radius covering origin handle + full arrow shaft + tip cone/cube
    const float thresh = L * 0.34f;
    int best_axis = -1;
    float best_d = thresh;
    for (int axis = 0; axis < 3; ++axis) {
        std::array<float, 3> p0 = c;
        std::array<float, 3> p1 = c;
        p0[axis] -= L * 0.12f;
        p1[axis] += L * 1.18f;
        const float d = rayToSegmentDistance(ray_origin, ray_dir, p0, p1);
        if (d < best_d) {
            best_d = d;
            best_axis = axis;
        }
    }
    return best_axis;
}

static float closestParamOnAxis(
    const std::array<float, 3>& ro,
    const std::array<float, 3>& rd,
    const std::array<float, 3>& c,
    int axis)
{
    std::array<float, 3> v{0.0f, 0.0f, 0.0f};
    v[axis] = 1.0f;
    const float ux = rd[0], uy = rd[1], uz = rd[2];
    const float vx = v[0], vy = v[1], vz = v[2];
    const float wx = ro[0] - c[0], wy = ro[1] - c[1], wz = ro[2] - c[2];
    const float a = ux * ux + uy * uy + uz * uz;
    const float b = ux * vx + uy * vy + uz * vz;
    const float e = vx * wx + vy * wy + vz * wz;
    const float d = ux * wx + uy * wy + uz * wz;
    const float denom = a - b * b;
    if (std::fabs(denom) < 1e-5f) return 0.0f;
    return (a * e - b * d) / denom;
}

void InRealmSceneBuilder::dragGizmoAxis(
    int axis,
    const std::array<float, 3>& prev_origin,
    const std::array<float, 3>& prev_dir,
    const std::array<float, 3>& cur_origin,
    const std::array<float, 3>& cur_dir)
{
    if (axis < 0 || axis > 2) return;
    const std::array<float, 3> c = selectedWorldCenter();
    const float t0 = closestParamOnAxis(prev_origin, prev_dir, c, axis);
    const float t1 = closestParamOnAxis(cur_origin, cur_dir, c, axis);
    const float delta = std::clamp(t1 - t0, -25.0f, 25.0f);
    if (std::fabs(delta) < 1e-5f) return;

    std::lock_guard<std::mutex> lock(mtx_);
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) return;
    if (gizmo_mode_ == GizmoMode::Rotate) {
        // Compute true angular delta on the rotation ring's plane
        const float d0 = prev_dir[axis];
        const float d1 = cur_dir[axis];
        float deg_delta = 0.0f;
        if (std::fabs(d0) > 0.05f && std::fabs(d1) > 0.05f) {
            const float t_prev = (c[axis] - prev_origin[axis]) / d0;
            const float t_cur  = (c[axis] - cur_origin[axis]) / d1;
            if (t_prev > 0.0f && t_cur > 0.0f) {
                const float p0[3] = {
                    prev_origin[0] + prev_dir[0] * t_prev - c[0],
                    prev_origin[1] + prev_dir[1] * t_prev - c[1],
                    prev_origin[2] + prev_dir[2] * t_prev - c[2]
                };
                const float p1[3] = {
                    cur_origin[0] + cur_dir[0] * t_cur - c[0],
                    cur_origin[1] + cur_dir[1] * t_cur - c[1],
                    cur_origin[2] + cur_dir[2] * t_cur - c[2]
                };
                const int u = (axis + 1) % 3;
                const int v = (axis + 2) % 3;
                const float a0 = std::atan2(p0[v], p0[u]);
                const float a1 = std::atan2(p1[v], p1[u]);
                float da = a1 - a0;
                const float kPi = 3.14159265358979323846f;
                if (da > kPi) da -= 2.0f * kPi;
                if (da < -kPi) da += 2.0f * kPi;
                deg_delta = da * (180.0f / kPi);
            }
        }
        if (std::fabs(deg_delta) < 1e-4f) {
            deg_delta = delta * 35.0f;
        }
        items_[selected_index_].rotation_deg[axis] = std::fmod(
            items_[selected_index_].rotation_deg[axis] + deg_delta, 360.0f);
        return;
    }
    if (gizmo_mode_ == GizmoMode::Scale) {
        const float factor = std::clamp(1.0f + delta * 0.25f, 0.5f, 2.0f);
        for (int k = 0; k < 3; ++k) {
            items_[selected_index_].scale[k] = std::clamp(items_[selected_index_].scale[k] * factor, 0.05f, 50.0f);
        }
        return;
    }
    if (axis == 2) {
        items_[selected_index_].position[2] += delta;
    } else {
        const float wx = (axis == 0) ? delta : 0.0f;
        const float wy = (axis == 1) ? delta : 0.0f;
        const float c_y = std::cos(-world_yaw_rad_);
        const float s_y = std::sin(-world_yaw_rad_);
        items_[selected_index_].position[0] += wx * c_y - wy * s_y;
        items_[selected_index_].position[1] += wx * s_y + wy * c_y;
    }
}

std::string InRealmSceneBuilder::buildManifestJson(const std::string& scene_id, const std::string& title) const {
    auto items = itemsSnapshot();
    float yaw_deg = 0.0f;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        yaw_deg = world_yaw_rad_ * (180.0f / 3.14159265358979323846f);
    }
    boost::json::object root;
    root["format"] = "inrealm-scene-pack";
    root["formatVersion"] = 2;

    boost::json::object sc;
    sc["id"] = scene_id;
    sc["title"] = title;
    root["scene"] = sc;

    boost::json::object scene_root;
    scene_root["id"] = "scene_root";
    scene_root["pivot"] = boost::json::array{0.0, 0.0, 0.0};
    scene_root["rotationYawDegrees"] = yaw_deg;
    scene_root["alignment"] = "parcel_center";
    scene_root["elevationMode"] = "parcel_ground";
    root["root"] = scene_root;

    boost::json::array models_arr;
    for (const auto& item : items) {
        boost::json::object m;
        m["id"] = item.id;
        m["name"] = item.name;
        m["kind"] = item.kind;
        if (!item.local_glb_path.empty()) {
            std::string fname = std::filesystem::path(item.local_glb_path).filename().string();
            m["asset"] = "assets/models/" + fname;
        } else if (!item.cloud_asset_path.empty()) {
            m["asset"] = item.cloud_asset_path;
        } else {
            m["asset"] = "assets/models/" + item.id + ".glb";
            m["pendingUpload"] = true;
        }
        m["position"] = boost::json::array{item.position[0], item.position[1], item.position[2]};
        float half_yaw = item.rotation_deg[2] * (3.1415926535f / 180.0f) * 0.5f;
        m["rotation"] = boost::json::array{0.0, 0.0, std::sin(half_yaw), std::cos(half_yaw)};
        m["scale"] = boost::json::array{item.scale[0], item.scale[1], item.scale[2]};
        m["allowCopy"] = item.allow_copy;
        if (!item.owned_item_id.empty()) {
            m["ownedItemId"] = item.owned_item_id;
        }
        models_arr.push_back(m);
    }

    boost::json::object content;
    content["models"] = models_arr;
    root["content"] = content;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (!current_water_path_.empty()) {
            root["water"] = current_water_path_;
        }
    }
    return boost::json::serialize(root);
}

bool InRealmSceneBuilder::exportLayoutJson(const std::string& title, const std::string& out_path, std::string& out_error) const {
    try {
        std::filesystem::path p(out_path);
        if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path());
        std::ofstream ofs(out_path, std::ios::binary);
        if (!ofs) {
            out_error = "Cannot write to " + out_path;
            return false;
        }
        ofs << buildManifestJson("local_draft", title);
        return true;
    } catch (const std::exception& e) {
        out_error = e.what();
        return false;
    }
}

void InRealmSceneBuilder::saveAndPublishSceneAsync(
    const std::string& cloud_api_base,
    const std::string& api_key,
    const std::string& gateway_token,
    const std::string& region_name,
    const std::string& title,
    std::function<void(bool, const std::string&)> callback)
{
    auto items = itemsSnapshot();
    const std::string source_scene_id = currentCloudSceneId();
    LLCoros::instance().launch("InRealmSaveAsSceneCoro", [this, cloud_api_base, api_key, gateway_token, region_name, title, items, source_scene_id, callback]() {
        LLCore::HttpOptions::ptr_t options = std::make_shared<LLCore::HttpOptions>();
        options->setFollowRedirects(false);
        LLCoreHttpUtil::HttpCoroutineAdapter::ptr_t adapter =
            std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmSceneBuilderSave", LLCore::HttpRequest::DEFAULT_POLICY_ID);
        LLCore::HttpRequest::ptr_t req = std::make_shared<LLCore::HttpRequest>();

        auto makeHeaders = [&](const std::string& ct) {
            LLCore::HttpHeaders::ptr_t h = std::make_shared<LLCore::HttpHeaders>();
            h->append("Content-Type", ct);
            h->append("Accept", "application/json");
            h->append("X-API-Key", api_key);
            return h;
        };

        // 1. Duplicate existing cloud scene (preserves all cloud GLBs + water.json), or create blank scene
        LLSD res1;
        if (!source_scene_id.empty()) {
            LLCore::BufferArray::ptr_t empty_buf(new LLCore::BufferArray());
            res1 = adapter->postRawAndSuspend(req, cloud_api_base + "/api/v1/scenes/" + source_scene_id + "/duplicate", empty_buf, options, makeHeaders("application/json"));
        } else {
            boost::json::object create_body;
            create_body["title"] = title;
            create_body["visibility"] = "unlisted";
            std::string create_str = boost::json::serialize(create_body);
            LLCore::BufferArray::ptr_t buf1(new LLCore::BufferArray());
            buf1->append(create_str.data(), create_str.size());
            res1 = adapter->postRawAndSuspend(req, cloud_api_base + "/api/v1/scenes", buf1, options, makeHeaders("application/json"));
        }
        LLCore::HttpStatus st1 = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
            res1[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
        if (!st1) {
            if (callback) callback(false, "Create/duplicate scene failed: " + st1.toString());
            return;
        }
        const auto& bin1 = res1[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
        std::string json1(bin1.begin(), bin1.end());
        std::string scene_id;
        try {
            auto v = boost::json::parse(json1);
            if (v.is_object() && v.as_object().if_contains("id")) {
                auto s = v.as_object().at("id").as_string();
                scene_id.assign(s.c_str(), s.size());
            }
        } catch (...) {}
        if (scene_id.empty()) {
            if (callback) callback(false, "Missing scene id in response");
            return;
        }

        // 2. Upload all unique local GLB files
        std::unordered_map<std::string, bool> uploaded;
        for (const auto& item : items) {
            if (item.local_glb_path.empty() || uploaded[item.local_glb_path]) continue;
            std::ifstream ifs(item.local_glb_path, std::ios::binary);
            if (!ifs) continue;
            std::vector<char> bytes((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            std::string fname = std::filesystem::path(item.local_glb_path).filename().string();

            const std::string boundary = "----InRealmBoundary7MA4YWxkTrZu0gW";
            std::string head = "--" + boundary + "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"" + fname + "\"\r\nContent-Type: model/gltf-binary\r\n\r\n";
            std::string tail = "\r\n--" + boundary + "--\r\n";

            std::vector<uint8_t> mp_bytes;
            mp_bytes.reserve(head.size() + bytes.size() + tail.size());
            mp_bytes.insert(mp_bytes.end(), head.begin(), head.end());
            mp_bytes.insert(mp_bytes.end(), bytes.begin(), bytes.end());
            mp_bytes.insert(mp_bytes.end(), tail.begin(), tail.end());

            LLSD res_up = adapter->putAndSuspend(
                req,
                cloud_api_base + "/api/v1/scenes/" + scene_id + "/assets/assets/models/" + fname,
                LLSD(mp_bytes),
                options,
                makeHeaders("multipart/form-data; boundary=" + boundary)
            );
            LLCore::HttpStatus st_up = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
                res_up[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
            if (!st_up) {
                if (callback) callback(false, "Upload " + fname + " failed: " + st_up.toString());
                return;
            }
            uploaded[item.local_glb_path] = true;
        }

        // 3. POST /api/v1/scenes/{id}/revisions
        std::string manifest_str = buildManifestJson(scene_id, title);
        std::string rev_body = "{\"manifest\":" + manifest_str + "}";
        LLCore::BufferArray::ptr_t buf3(new LLCore::BufferArray());
        buf3->append(rev_body.data(), rev_body.size());
        LLSD res3 = adapter->postRawAndSuspend(req, cloud_api_base + "/api/v1/scenes/" + scene_id + "/revisions", buf3, options, makeHeaders("application/json"));
        LLCore::HttpStatus st3 = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
            res3[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
        if (!st3) {
            if (callback) callback(false, "Create revision failed: " + st3.toString());
            return;
        }

        // 4. Publish scene & set title via POST /api/v1/scenes/{id}/publish
        boost::json::object pub_obj;
        pub_obj["title"] = title;
        std::string pub_body = boost::json::serialize(pub_obj);
        LLCore::BufferArray::ptr_t buf4(new LLCore::BufferArray());
        buf4->append(pub_body.data(), pub_body.size());
        LLSD res4 = adapter->postRawAndSuspend(req, cloud_api_base + "/api/v1/scenes/" + scene_id + "/publish", buf4, options, makeHeaders("application/json"));
        LLCore::HttpStatus st4 = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
            res4[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
        if (!st4) {
            if (callback) callback(false, "Publish failed: " + st4.toString());
            return;
        }

        // 5. Bind this newly saved scene to the current region so re-entering loads it!
        if (!gateway_token.empty() && !region_name.empty()) {
            boost::json::object act_obj;
            act_obj["region_name"] = region_name;
            act_obj["scene_id"] = scene_id;
            std::string act_body = boost::json::serialize(act_obj);
            LLCore::BufferArray::ptr_t buf5(new LLCore::BufferArray());
            buf5->append(act_body.data(), act_body.size());
            LLCore::HttpHeaders::ptr_t act_h = std::make_shared<LLCore::HttpHeaders>();
            act_h->append("Content-Type", "application/json");
            act_h->append("Accept", "application/json");
            act_h->append("X-InRealm-Gateway", gateway_token);
            LLSD res5 = adapter->postRawAndSuspend(req, cloud_api_base + "/api/v1/sl/activate-scene", buf5, options, act_h);
            LLCore::HttpStatus st5 = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
                res5[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
            if (!st5) {
                if (callback) callback(false, "Published " + scene_id + " (bind failed: " + st5.toString() + ")");
                return;
            }
        }

        {
            std::lock_guard<std::mutex> lk(mtx_);
            current_scene_id_ = scene_id;
        }
        if (callback) callback(true, "Saved, Published & Bound: " + scene_id);
    });
}

} // namespace hybridworld::inrealm
