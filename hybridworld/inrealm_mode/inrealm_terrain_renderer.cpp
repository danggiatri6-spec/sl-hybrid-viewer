#include "llviewerprecompiledheaders.h"
#include "inrealm_terrain_renderer.h"

#include "llgl.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llenvironment.h"
#include "llvertexbuffer.h"
#include "llviewertexture.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <unordered_map>

namespace hybridworld::inrealm {

namespace {

// Deterministic CPU 2D value noise & domain-warped fBm for scenic base biome terrains
inline float cpuHash21(float x, float y) {
    float p = std::sin(x * 127.1f + y * 311.7f) * 43758.5453123f;
    return p - std::floor(p);
}

inline float cpuVNoise(float x, float y) {
    float ix = std::floor(x);
    float iy = std::floor(y);
    float fx = x - ix;
    float fy = y - iy;
    float ux = fx * fx * (3.0f - 2.0f * fx);
    float uy = fy * fy * (3.0f - 2.0f * fy);
    float a = cpuHash21(ix, iy);
    float b = cpuHash21(ix + 1.0f, iy);
    float c = cpuHash21(ix, iy + 1.0f);
    float d = cpuHash21(ix + 1.0f, iy + 1.0f);
    return (a + (b - a) * ux) + ((c - a) + (a - b - c + d) * ux) * uy;
}

inline float cpuFbm(float x, float y, int octaves = 5) {
    float v = 0.0f;
    float amp = 0.5f;
    for (int i = 0; i < octaves; ++i) {
        v += amp * cpuVNoise(x, y);
        float nx = 0.8f * x + 0.6f * y;
        float ny = -0.6f * x + 0.8f * y;
        x = nx * 2.03f + 17.3f;
        y = ny * 2.03f + 31.7f;
        amp *= 0.5f;
    }
    return v;
}

inline float cpuRidged(float x, float y, int octaves = 4) {
    float v = 0.0f;
    float amp = 0.55f;
    float weight = 1.0f;
    for (int i = 0; i < octaves; ++i) {
        float n = 1.0f - std::fabs(cpuVNoise(x, y) * 2.0f - 1.0f);
        n = n * n * weight;
        weight = std::clamp(n * 1.6f, 0.25f, 1.0f);
        v += n * amp;
        float nx = 0.8f * x + 0.6f * y;
        float ny = -0.6f * x + 0.8f * y;
        x = nx * 2.08f + 11.4f;
        y = ny * 2.08f + 23.9f;
        amp *= 0.48f;
    }
    return v;
}

inline float smootherstep(float edge0, float edge1, float x) {
    float t = std::clamp((x - edge0) / std::max(edge1 - edge0, 1e-5f), 0.0f, 1.0f);
    return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
}

inline float streamCenterX(float ly) {
    return 44.0f + 16.0f * std::sin(ly * 0.015f + 0.45f) + 6.5f * std::sin(ly * 0.034f - 1.15f);
}

} // namespace

TerrainLayerSpec buildBaseBiomeTerrainSpec(
    const std::string& scene_id,
    const std::array<float, 3>& anchor_pos,
    float yaw_rad,
    int biome_mode,
    float slope_intensity)
{
    constexpr uint32_t kGrid = 193;
    constexpr float kSizeMeters = 1024.0f;
    constexpr float kHalfSize = kSizeMeters * 0.5f;
    // Guaranteed >= 64x64m central flat walkable plateau (68x68m flat core)
    constexpr float kFlatHalfExtent = 34.0f;

    const float intensity = std::clamp(slope_intensity, 0.0f, 2.0f);

    TerrainLayerSpec spec;
    spec.scene_id = scene_id;
    spec.revision_number = 1;
    spec.anchor_position = anchor_pos;
    spec.rotation_yaw_rad = yaw_rad;
    spec.size_meters = {kSizeMeters, kSizeMeters};
    spec.grid_width = kGrid;
    spec.grid_height = kGrid;
    spec.enable_local_collision = false;

    std::vector<float> raw_h(static_cast<size_t>(kGrid) * kGrid, 0.0f);
    std::vector<float> stream_water_mask(static_cast<size_t>(kGrid) * kGrid, 0.0f);
    float min_h = 0.0f;
    float max_h = 0.5f;

    for (uint32_t gy = 0; gy < kGrid; ++gy) {
        const float ly = (static_cast<float>(gy) / static_cast<float>(kGrid - 1)) * kSizeMeters - kHalfSize;
        for (uint32_t gx = 0; gx < kGrid; ++gx) {
            const float lx = (static_cast<float>(gx) / static_cast<float>(kGrid - 1)) * kSizeMeters - kHalfSize;
            const size_t idx = static_cast<size_t>(gy) * kGrid + gx;

            const float ox = std::max(std::fabs(lx) - kFlatHalfExtent, 0.0f);
            const float oy = std::max(std::fabs(ly) - kFlatHalfExtent, 0.0f);
            const float d_flat = std::hypot(ox, oy);

            const float wx = cpuFbm(lx * 0.0045f + 3.1f, ly * 0.0045f + 7.4f, 3) - 0.5f;
            const float wy = cpuFbm(lx * 0.0045f + 19.7f, ly * 0.0045f - 5.2f, 3) - 0.5f;
            const float sx = lx + wx * 64.0f;
            const float sy = ly + wy * 64.0f;

            float h = 0.0f;

            if (biome_mode == 4 || biome_mode == 1) {
                // Swiss Flat Meadow: wide tranquil 68x68m+ flat meadow + gentle pastoral knolls + soft foothills
                const float near_blend = smootherstep(2.0f, 48.0f, d_flat);
                const float far_blend  = smootherstep(155.0f, 390.0f, d_flat);
                const float pastoral = cpuFbm(sx * 0.0065f, sy * 0.0065f, 4);
                const float rolling_hills = std::max(0.0f, pastoral - 0.34f) * 16.0f * (0.45f + 0.55f * intensity);
                const float foothills = cpuRidged(sx * 0.0038f + 4.2f, sy * 0.0038f - 2.8f, 4) * 58.0f * (0.4f + 0.6f * intensity);
                h = near_blend * rolling_hills + far_blend * foothills;
            } else if (biome_mode == 5) {
                // Swiss Sloped Alpine Meadow: flat 68x68m center + sweeping green amphitheater slopes + Alpine ridges
                const float slope_blend = smootherstep(0.0f, 34.0f, d_flat);
                const float mid_blend   = smootherstep(18.0f, 155.0f, d_flat);
                const float peak_blend  = smootherstep(140.0f, 360.0f, d_flat);
                const float angle = std::atan2(ly, lx);
                const float valley_open = 0.58f + 0.42f * (0.5f + 0.5f * std::cos(angle - 2.25f));
                const float pasture_fbm = cpuFbm(sx * 0.0062f + 1.7f, sy * 0.0062f + 4.9f, 5);
                const float gentle_slope = (0.35f + 0.65f * pasture_fbm) * (10.0f + 32.0f * mid_blend) * valley_open;
                const float micro_swells = (cpuFbm(lx * 0.018f, ly * 0.018f, 3) - 0.42f) * 4.5f;
                const float alpine_ridge = cpuRidged(sx * 0.0042f + 8.5f, sy * 0.0042f - 6.1f, 5);
                const float peaks = std::pow(std::clamp(alpine_ridge, 0.0f, 1.4f), 1.35f) * 128.0f * (0.55f + 0.45f * valley_open);
                h = (slope_blend * std::max(0.0f, gentle_slope + micro_swells) + peak_blend * peaks) * intensity;
            } else if (biome_mode == 6 || biome_mode == 3) {
                // Alpine Snowfield: flat 68x68m snowy plateau + wind-sculpted snowdrifts + dramatic snow peaks
                const float drift_blend = smootherstep(0.0f, 38.0f, d_flat);
                const float peak_blend  = smootherstep(115.0f, 350.0f, d_flat);
                const float drifts = (cpuFbm(sx * 0.0085f + 2.3f, sy * 0.0085f - 1.4f, 4) - 0.25f) * 20.0f;
                const float glacial_peaks = std::pow(std::clamp(cpuRidged(sx * 0.0048f - 3.2f, sy * 0.0048f + 5.7f, 5), 0.0f, 1.5f), 1.3f) * 135.0f;
                h = (drift_blend * std::max(0.0f, drifts) + peak_blend * glacial_peaks) * (0.5f + 0.5f * intensity);
            } else if (biome_mode == 7) {
                // Stream Valley: flat 68x68m riverside meadow + crystal meandering alpine brook along east valley + hills
                const float cx = streamCenterX(ly);
                const float d_stream = std::fabs(lx - cx);
                const float w_stream = 5.2f + 1.8f * std::sin(ly * 0.024f);
                const float channel_t = smootherstep(w_stream + 6.5f, w_stream * 0.55f, d_stream);
                const float water_t   = smootherstep(w_stream + 1.1f, w_stream - 1.2f, d_stream);
                stream_water_mask[idx] = water_t;

                // Keep the stream valley carved low even in the far hills
                const float bank_clear = smootherstep(w_stream + 2.0f, w_stream + 28.0f, d_stream);
                const float slope_blend = smootherstep(0.0f, 36.0f, d_flat) * bank_clear;
                const float peak_blend  = smootherstep(150.0f, 380.0f, d_flat) * bank_clear;
                const float hills = std::max(0.0f, cpuFbm(sx * 0.0068f + 5.1f, sy * 0.0068f - 2.2f, 4) - 0.22f) * 38.0f;
                const float ridges = cpuRidged(sx * 0.0042f + 1.2f, sy * 0.0042f + 7.1f, 4) * 95.0f;
                h = (slope_blend * hills + peak_blend * ridges) * (0.45f + 0.55f * intensity) - channel_t * 1.15f;
            } else if (biome_mode == 8 || biome_mode == 2) {
                // Desert Dunes: flat 68x68m courtyard + sharp-crested Sahara/Gobi sand dunes + distant desert mesas
                const float dune_blend = smootherstep(0.0f, 38.0f, d_flat);
                const float mesa_blend = smootherstep(170.0f, 410.0f, d_flat);
                // Directional wind-carved sand dune ridges
                const float dx_warp = lx * 0.011f + ly * 0.0045f + cpuFbm(lx * 0.005f, ly * 0.005f, 3) * 2.4f;
                const float dune_ridge = 1.0f - std::fabs(std::sin(dx_warp * 1.8f));
                const float dune_h = std::pow(dune_ridge, 1.45f) * (14.0f + 26.0f * cpuFbm(sx * 0.004f, sy * 0.004f, 3));
                const float raw_mesa = cpuFbm(sx * 0.0055f + 9.0f, sy * 0.0055f - 4.0f, 4);
                const float mesa = smootherstep(0.45f, 0.62f, raw_mesa) * 62.0f;
                h = (dune_blend * dune_h + mesa_blend * mesa) * (0.45f + 0.55f * intensity);
            } else if (biome_mode == 9) {
                // Autumn Plains: wide golden 68x68m flat meadow + sweeping soft golden hills & sunlit valleys
                const float hill_blend = smootherstep(0.0f, 42.0f, d_flat);
                const float far_blend  = smootherstep(155.0f, 385.0f, d_flat);
                const float rolling = std::max(0.0f, cpuFbm(sx * 0.0055f - 4.3f, sy * 0.0055f + 2.8f, 5) - 0.24f) * 34.0f;
                const float far_hills = cpuFbm(sx * 0.0038f + 12.0f, sy * 0.0038f + 6.0f, 4) * 76.0f;
                h = (hill_blend * rolling + far_blend * far_hills) * (0.45f + 0.55f * intensity);
            } else {
                // Forest Glade (biome_mode == 10): flat 68x68m open sunlit clearing + rolling forested hills
                const float hill_blend = smootherstep(0.0f, 36.0f, d_flat);
                const float peak_blend = smootherstep(160.0f, 390.0f, d_flat);
                const float woodland = std::max(0.0f, cpuFbm(sx * 0.0072f + 6.2f, sy * 0.0072f - 3.4f, 4) - 0.20f) * 32.0f;
                const float mountain = cpuRidged(sx * 0.0040f - 5.1f, sy * 0.0040f + 8.3f, 4) * 92.0f;
                h = (hill_blend * woodland + peak_blend * mountain) * (0.45f + 0.55f * intensity);
            }

            raw_h[idx] = h;
            min_h = std::min(min_h, h);
            max_h = std::max(max_h, h);
        }
    }

    const float span = std::max(max_h - min_h, 0.5f);
    spec.height_range_meters = {min_h, min_h + span};
    spec.normalized_heights.resize(raw_h.size());
    spec.splat_weights.resize(raw_h.size());

    const float step = kSizeMeters / static_cast<float>(kGrid - 1);
    for (uint32_t gy = 0; gy < kGrid; ++gy) {
        for (uint32_t gx = 0; gx < kGrid; ++gx) {
            const size_t idx = static_cast<size_t>(gy) * kGrid + gx;
            const float h = raw_h[idx];
            spec.normalized_heights[idx] = std::clamp((h - min_h) / span, 0.0f, 1.0f);

            const uint32_t xm = (gx > 0) ? gx - 1 : gx;
            const uint32_t xp = (gx + 1 < kGrid) ? gx + 1 : gx;
            const uint32_t ym = (gy > 0) ? gy - 1 : gy;
            const uint32_t yp = (gy + 1 < kGrid) ? gy + 1 : gy;
            const float dzdx = (raw_h[gy * kGrid + xp] - raw_h[gy * kGrid + xm]) / (static_cast<float>(xp - xm) * step);
            const float dzdy = (raw_h[yp * kGrid + gx] - raw_h[ym * kGrid + gx]) / (static_cast<float>(yp - ym) * step);
            const float nz = 1.0f / std::sqrt(1.0f + dzdx * dzdx + dzdy * dzdy);
            const float slope = 1.0f - std::clamp(nz, 0.0f, 1.0f);

            if (biome_mode == 7) {
                // Stream Valley: R = stream water mask, G = riverside grass, B = cliff/boulder rock
                const float water_w = stream_water_mask[idx];
                const float rock_w  = std::clamp((slope - 0.22f) * 3.8f, 0.0f, 1.0f) * (1.0f - water_w);
                const float grass_w = std::max(0.0f, 1.0f - water_w - rock_w);
                const float wsum = std::max(water_w + grass_w + rock_w, 1e-5f);
                spec.splat_weights[idx] = {water_w / wsum, grass_w / wsum, rock_w / wsum};
            } else if (biome_mode == 8 || biome_mode == 2) {
                // Desert Dunes: R = golden sand, G = sparse scrub grass mask, B = sandstone rock
                const float rock_w  = std::clamp((slope - 0.28f) * 4.2f, 0.0f, 1.0f);
                const float scrub_w = std::clamp((0.08f - slope) * 4.0f, 0.0f, 0.25f) * (1.0f - rock_w);
                const float sand_w  = std::max(0.0f, 1.0f - rock_w - scrub_w);
                const float wsum = std::max(sand_w + scrub_w + rock_w, 1e-5f);
                spec.splat_weights[idx] = {sand_w / wsum, scrub_w / wsum, rock_w / wsum};
            } else if (biome_mode == 6 || biome_mode == 3) {
                // Alpine Snowfield: R = snow, G = sparse frosted tufts, B = dark slate cliff
                const float rock_w = std::clamp((slope - 0.26f) * 4.2f, 0.0f, 1.0f);
                const float tuft_w = std::clamp((0.12f - slope) * 2.0f, 0.0f, 0.22f) * (1.0f - rock_w);
                const float snow_w = std::max(0.0f, 1.0f - rock_w - tuft_w);
                const float wsum = std::max(snow_w + tuft_w + rock_w, 1e-5f);
                spec.splat_weights[idx] = {snow_w / wsum, tuft_w / wsum, rock_w / wsum};
            } else {
                // Swiss Meadow (4), Swiss Alpine (5), Autumn Plains (9), Forest Glade (10)
                const float rock_w  = std::clamp((slope - 0.24f) * 3.8f + std::max(0.0f, h - 58.0f) * 0.018f, 0.0f, 1.0f);
                const float dirt_w  = std::clamp((slope - 0.16f) * 1.4f, 0.0f, 0.22f) * (1.0f - rock_w);
                const float grass_w = std::max(0.0f, 1.0f - rock_w - dirt_w);
                const float wsum = std::max(dirt_w + grass_w + rock_w, 1e-5f);
                spec.splat_weights[idx] = {dirt_w / wsum, grass_w / wsum, rock_w / wsum};
            }
        }
    }

    return spec;
}

TerrainLayerSpec buildSwissAlpineTerrainSpec(
    const std::string& scene_id,
    const std::array<float, 3>& anchor_pos,
    float yaw_rad,
    bool sloped_alpine,
    float slope_intensity)
{
    return buildBaseBiomeTerrainSpec(scene_id, anchor_pos, yaw_rad, sloped_alpine ? 5 : 4, slope_intensity);
}

BuiltTerrainMesh InRealmTerrainRenderer::buildTerrainMesh(const TerrainLayerSpec& spec) {
    BuiltTerrainMesh out;
    out.scene_id = spec.scene_id;
    out.anchor_position = spec.anchor_position;
    out.rotation_yaw_rad = spec.rotation_yaw_rad;
    out.size_meters = spec.size_meters;
    out.grid_width = spec.grid_width;
    out.grid_height = spec.grid_height;

    if (spec.grid_width < 2 || spec.grid_height < 2 ||
        spec.normalized_heights.size() < static_cast<size_t>(spec.grid_width) * spec.grid_height) {
        return out;
    }

    const uint32_t W = spec.grid_width;
    const uint32_t H = spec.grid_height;
    const float dx = spec.size_meters[0] / static_cast<float>(W - 1);
    const float dy = spec.size_meters[1] / static_cast<float>(H - 1);
    const float min_h = spec.height_range_meters[0];
    const float span_h = spec.height_range_meters[1] - min_h;

    const float half_w = spec.size_meters[0] * 0.5f;
    const float half_h = spec.size_meters[1] * 0.5f;
    const float base_x = spec.anchor_position[0];
    const float base_y = spec.anchor_position[1];
    const float base_z = spec.anchor_position[2];
    const float cos_yaw = std::cos(spec.rotation_yaw_rad);
    const float sin_yaw = std::sin(spec.rotation_yaw_rad);

    auto localZ = [&](uint32_t gx, uint32_t gy) -> float {
        float norm = std::clamp(spec.normalized_heights[gy * W + gx], 0.0f, 1.0f);
        return min_h + norm * span_h;
    };

    out.vertices.resize(static_cast<size_t>(W) * H);
    out.height_normal_mask_rgba.resize(static_cast<size_t>(W) * H * 4);

    for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < W; ++x) {
            uint32_t idx = y * W + x;
            float lz = localZ(x, y);

            uint32_t xm = (x > 0) ? x - 1 : x;
            uint32_t xp = (x + 1 < W) ? x + 1 : x;
            uint32_t ym = (y > 0) ? y - 1 : y;
            uint32_t yp = (y + 1 < H) ? y + 1 : y;

            float dzdx = (localZ(xp, y) - localZ(xm, y)) / (static_cast<float>(xp - xm) * dx);
            float dzdy = (localZ(x, yp) - localZ(x, ym)) / (static_cast<float>(yp - ym) * dy);

            float nx = -dzdx;
            float ny = -dzdy;
            float nz = 1.0f;
            float inv_len = 1.0f / std::sqrt(nx * nx + ny * ny + nz * nz);
            nx *= inv_len;
            ny *= inv_len;
            nz *= inv_len;

            const float lx = static_cast<float>(x) * dx - half_w;
            const float ly = static_cast<float>(y) * dy - half_h;

            TerrainVertex v;
            v.position = {
                base_x + (lx * cos_yaw - ly * sin_yaw),
                base_y + (lx * sin_yaw + ly * cos_yaw),
                base_z + lz
            };
            v.normal = {
                nx * cos_yaw - ny * sin_yaw,
                nx * sin_yaw + ny * cos_yaw,
                nz
            };
            v.uv = {
                static_cast<float>(x) * dx,
                static_cast<float>(y) * dy
            };

            if (spec.splat_weights.size() == out.vertices.size()) {
                v.material_weights = spec.splat_weights[idx];
            } else {
                float norm_h = std::clamp(spec.normalized_heights[idx], 0.0f, 1.0f);
                float slope = 1.0f - std::clamp(nz, 0.0f, 1.0f);

                float rock_w = std::clamp(std::max(0.0f, slope - 0.18f) * 4.5f + std::max(0.0f, norm_h - 0.72f) * 2.5f, 0.0f, 1.0f);
                float sand_w = std::clamp((0.24f - norm_h) * 5.0f, 0.0f, 1.0f) * (1.0f - rock_w);
                float grass_w = std::max(0.0f, 1.0f - rock_w - sand_w);

                float sum = sand_w + grass_w + rock_w;
                if (sum > 1e-5f) {
                    v.material_weights = {sand_w / sum, grass_w / sum, rock_w / sum};
                } else {
                    v.material_weights = {0.0f, 1.0f, 0.0f};
                }
            }

            out.vertices[idx] = v;

            const float grass_mask = std::clamp(v.material_weights[1] * (1.0f - v.material_weights[2] * 0.85f), 0.0f, 1.0f);
            out.height_normal_mask_rgba[idx * 4 + 0] = v.position[2];
            out.height_normal_mask_rgba[idx * 4 + 1] = v.normal[0];
            out.height_normal_mask_rgba[idx * 4 + 2] = v.normal[1];
            out.height_normal_mask_rgba[idx * 4 + 3] = grass_mask;
        }
    }

    out.indices.reserve(static_cast<size_t>(W - 1) * (H - 1) * 6);
    for (uint32_t y = 0; y + 1 < H; ++y) {
        for (uint32_t x = 0; x + 1 < W; ++x) {
            uint32_t i0 = y * W + x;
            uint32_t i1 = i0 + 1;
            uint32_t i2 = (y + 1) * W + x;
            uint32_t i3 = i2 + 1;
            out.indices.push_back(i0);
            out.indices.push_back(i1);
            out.indices.push_back(i2);
            out.indices.push_back(i1);
            out.indices.push_back(i3);
            out.indices.push_back(i2);
        }
    }

    return out;
}

namespace {

const char* kTerrainVertexShader = R"GLSL(
#version 330 core

layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_normal;
layout(location = 2) in vec2 a_uv;
layout(location = 3) in vec3 a_weights;

uniform mat4 u_modelview;
uniform mat4 u_projection;

out vec3 v_world_pos;
out vec3 v_normal;
out vec2 v_uv;
out vec3 v_weights;

void main()
{
    v_world_pos = a_pos;
    v_normal = normalize(a_normal);
    v_uv = a_uv;
    v_weights = a_weights;
    gl_Position = u_projection * u_modelview * vec4(a_pos, 1.0);
}
)GLSL";

const char* kTerrainFragmentShader = R"GLSL(
#version 330 core

in vec3 v_world_pos;
in vec3 v_normal;
in vec2 v_uv;
in vec3 v_weights;

uniform vec3 u_camera_pos;
uniform vec3 u_sun_dir;
uniform vec3 u_sun_color;
uniform vec3 u_ambient_color;
uniform vec3 u_zenith_color;
uniform vec3 u_horizon_color;
uniform float u_time;
uniform float u_anchor_z;
uniform float u_wind_speed;
uniform float u_flower_density;
uniform int u_biome_mode;

out vec4 frag_color;

float hash21(vec2 p) {
    p = fract(p * vec2(127.1, 311.7));
    p += dot(p, p + 34.23);
    return fract(p.x * p.y);
}

float vnoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(
        mix(hash21(i), hash21(i + vec2(1.0, 0.0)), u.x),
        mix(hash21(i + vec2(0.0, 1.0)), hash21(i + vec2(1.0, 1.0)), u.x),
        u.y
    );
}

float fbm(vec2 p) {
    float v = 0.0;
    float a = 0.5;
    mat2 rot = mat2(0.8, 0.6, -0.6, 0.8);
    for (int i = 0; i < 4; ++i) {
        v += a * vnoise(p);
        p = rot * p * 2.04 + vec2(13.7, 29.1);
        a *= 0.5;
    }
    return v;
}

vec3 applyAlpineFog(vec3 lit, float cam_dist, vec3 fog_tint, float fog_range) {
    float fog_t = 1.0 - exp(-pow(cam_dist / fog_range, 1.55));
    fog_t = clamp(fog_t * 0.84, 0.0, 0.84);
    lit = mix(lit, fog_tint, fog_t);
    lit = lit / (lit + vec3(0.22)) * 1.16;
    return clamp(lit, 0.0, 1.0);
}

void main()
{
    vec2 wp = v_world_pos.xy;
    vec3 w = max(v_weights, vec3(0.0));
    float wsum = max(w.x + w.y + w.z, 1e-4);
    w /= wsum;

    vec3 L = normalize(u_sun_dir);
    vec3 V = normalize(u_camera_pos - v_world_pos);
    float cam_dist = length(u_camera_pos - v_world_pos);
    float local_h = v_world_pos.z - u_anchor_z;
    float slope = 1.0 - clamp(v_normal.z, 0.0, 1.0);

    // === 6: ALPINE SNOWFIELD (雪地) ===
    if (u_biome_mode == 6 || u_biome_mode == 3) {
        float drift_rip = sin(wp.x * 0.45 + wp.y * 0.18 + fbm(wp * 0.08) * 4.5) * 0.5 + 0.5;
        float snow_macro = fbm(wp * 0.035);
        float snow_grain = vnoise(wp * 14.0);
        float sparkle = smoothstep(0.80, 0.98, vnoise(wp * 11.0) * vnoise(wp * 27.0 + vec2(V.x, V.y) * 3.0));

        vec3 snow_shadow = vec3(0.56, 0.70, 0.88);
        vec3 snow_lit    = vec3(0.92, 0.96, 1.00);
        vec3 snow_col = mix(snow_shadow, snow_lit, 0.55 + 0.45 * (snow_macro * 0.65 + drift_rip * 0.35));

        float rock_crack = abs(vnoise(wp * 1.6) * 2.0 - 1.0);
        vec3 slate_rock = mix(vec3(0.18, 0.21, 0.26), vec3(0.36, 0.39, 0.44), fbm(wp * 0.09))
                        * mix(0.68, 1.08, smoothstep(0.05, 0.42, rock_crack));

        float rock_blend = clamp(smoothstep(0.24, 0.44, slope), 0.0, 1.0);
        vec3 albedo = mix(snow_col, slate_rock, max(rock_blend, w.z));

        float bump = (drift_rip * 0.35 + snow_grain * 0.15) * (1.0 - rock_blend) + rock_crack * 0.75 * rock_blend;
        vec3 N = normalize(v_normal + vec3(dFdx(bump) * 0.65, dFdy(bump) * 0.65, 0.0));
        float ndotl = max(dot(N, L), 0.0);
        vec3 H = normalize(L + V);
        float spec = pow(max(dot(N, H), 0.0), 42.0) * (1.0 - rock_blend);

        vec3 sky_amb = mix(u_horizon_color * 0.55, u_zenith_color * 0.72 + vec3(0.18, 0.24, 0.32), 0.5);
        vec3 lit = albedo * (sky_amb * 0.82 + u_sun_color * (0.20 + 0.95 * ndotl))
                 + u_sun_color * (spec * 0.35 + sparkle * 0.55 * (0.3 + 0.7 * ndotl) * (1.0 - rock_blend));

        vec3 fog_col = mix(u_horizon_color, vec3(0.76, 0.85, 0.95), 0.38);
        frag_color = vec4(applyAlpineFog(lit, cam_dist, fog_col, 480.0), 1.0);
        return;
    }

    // === 8: DESERT DUNES (沙漠) ===
    if (u_biome_mode == 8 || u_biome_mode == 2) {
        float wind_rip = sin(wp.x * 3.1 + wp.y * 1.3 + fbm(wp * 0.35) * 4.2) * 0.5 + 0.5;
        float sand_macro = fbm(wp * 0.025);
        float sand_grain = vnoise(wp * 20.0);
        float quartz_glint = smoothstep(0.84, 0.98, vnoise(wp * 18.0) * vnoise(wp * 31.0));

        vec3 sand_warm = vec3(0.86, 0.67, 0.40);
        vec3 sand_ochre = vec3(0.68, 0.46, 0.24);
        vec3 sand_albedo = mix(sand_ochre, sand_warm, sand_macro * 0.6 + wind_rip * 0.4);
        sand_albedo *= (0.92 + 0.14 * sand_grain);

        float strata = sin(v_world_pos.z * 0.95 + fbm(wp * 0.07) * 5.0) * 0.5 + 0.5;
        vec3 sandstone = mix(vec3(0.46, 0.28, 0.16), vec3(0.68, 0.44, 0.26), strata * 0.6 + fbm(wp * 0.08) * 0.4);

        float rock_blend = clamp(smoothstep(0.24, 0.45, slope), 0.0, 1.0);
        vec3 albedo = mix(sand_albedo, sandstone, max(rock_blend, w.z));

        float bump = (wind_rip * 0.48 + sand_grain * 0.18) * (1.0 - rock_blend) + strata * 0.6 * rock_blend;
        vec3 N = normalize(v_normal + vec3(dFdx(bump) * 0.85, dFdy(bump) * 0.85, 0.0));
        float ndotl = max(dot(N, L), 0.0);
        vec3 H = normalize(L + V);
        float spec = pow(max(dot(N, H), 0.0), 24.0) * (1.0 - rock_blend) * 0.18;

        vec3 sky_amb = mix(vec3(0.46, 0.38, 0.30), u_horizon_color * 0.65, 0.5);
        vec3 lit = albedo * (sky_amb * 0.72 + u_sun_color * (0.14 + 1.12 * ndotl))
                 + u_sun_color * (spec + quartz_glint * 0.24 * ndotl * (1.0 - rock_blend));

        vec3 fog_col = mix(u_horizon_color, vec3(0.84, 0.72, 0.54), 0.42);
        frag_color = vec4(applyAlpineFog(lit, cam_dist, fog_col, 460.0), 1.0);
        return;
    }

    // === 4/5: SWISS ALPINE MEADOW, 7: STREAM VALLEY (溪流), 9: AUTUMN PLAINS (秋天原野), 10: FOREST GLADE (森林) ===
    if (u_biome_mode == 4 || u_biome_mode == 5 || u_biome_mode == 7 || u_biome_mode == 9 || u_biome_mode == 10) {
        float macro_patch = fbm(wp * 0.018);
        float mid_patch   = fbm(wp * 0.095 + vec2(4.2, -3.1));
        float fine_blade  = vnoise(wp * 4.5);
        float micro_blade = vnoise(wp * 16.0);

        float wind_phase = dot(wp, vec2(0.11, 0.07)) - u_time * 1.45 * max(u_wind_speed, 0.15) + fbm(wp * 0.035) * 3.5;
        float wind_wave = sin(wind_phase) * 0.5 + 0.5;

        // Palette selection per biome
        vec3 col_deep = vec3(0.08, 0.27, 0.05);
        vec3 col_mid  = vec3(0.16, 0.43, 0.08);
        vec3 col_lit  = vec3(0.32, 0.56, 0.13);
        if (u_biome_mode == 9) {
            // Autumn Plains: golden ochre, amber wheat, burnt sienna
            col_deep = vec3(0.34, 0.20, 0.06);
            col_mid  = vec3(0.58, 0.36, 0.09);
            col_lit  = vec3(0.80, 0.58, 0.16);
        } else if (u_biome_mode == 10) {
            // Forest Glade: mossy deep pine emerald, woodland fern green, warm sunlit clearing moss
            col_deep = vec3(0.05, 0.15, 0.04);
            col_mid  = vec3(0.10, 0.26, 0.06);
            col_lit  = vec3(0.20, 0.36, 0.09);
        }

        vec3 grass_albedo = mix(col_deep, col_mid, smoothstep(0.22, 0.78, macro_patch));
        grass_albedo = mix(grass_albedo, col_lit, smoothstep(0.35, 0.85, mid_patch) * 0.65);
        grass_albedo *= (0.86 + 0.22 * fine_blade) * (0.92 + 0.14 * micro_blade);
        grass_albedo *= (0.94 + 0.13 * wind_wave);

        // Fallen pine needles / mossy earth spots in Forest Glade
        if (u_biome_mode == 10) {
            float needle_mask = smoothstep(0.52, 0.82, fbm(wp * 0.075 + vec2(11.3, 5.1)));
            vec3 needle_col = vec3(0.18, 0.13, 0.07);
            grass_albedo = mix(grass_albedo, needle_col, needle_mask * 0.45);
        }

        // Subtle mid/far wildflower / fallen-leaf speckles
        float fl_cell = hash21(floor(wp * 1.8));
        float fl_dot  = smoothstep(0.68, 0.92, vnoise(wp * 6.5));
        float fl_mask = step(1.0 - u_flower_density * 0.24, fl_cell) * fl_dot * (1.0 - smoothstep(0.18, 0.32, slope));
        vec3 fl_col = (u_biome_mode == 9)
            ? ((fract(fl_cell * 17.3) < 0.55) ? vec3(0.84, 0.24, 0.08) : vec3(0.95, 0.68, 0.14))
            : ((fract(fl_cell * 17.3) < 0.52) ? vec3(0.96, 0.96, 0.90)
               : (fract(fl_cell * 17.3) < 0.82 ? vec3(0.95, 0.82, 0.18) : vec3(0.54, 0.48, 0.92)));
        grass_albedo = mix(grass_albedo, fl_col, fl_mask * 0.42);

        vec3 earth_albedo = mix(vec3(0.26, 0.21, 0.14), vec3(0.38, 0.32, 0.22), vnoise(wp * 2.8));

        // Alpine Limestone / Granite stratified rock on steep cliffs & high ridges
        float strata = sin(v_world_pos.z * 0.85 + fbm(wp * 0.08) * 6.0) * 0.5 + 0.5;
        float rock_macro = fbm(wp * 0.06);
        float rock_crack = abs(vnoise(wp * 1.4) * 2.0 - 1.0);
        vec3 rock_albedo = mix(vec3(0.30, 0.31, 0.33), vec3(0.56, 0.55, 0.52), rock_macro * 0.65 + strata * 0.35);
        rock_albedo *= mix(0.68, 1.06, smoothstep(0.06, 0.45, rock_crack));

        // High-altitude Alpine snow caps on distant peaks
        float snow_noise = fbm(wp * 0.032) * 18.0;
        float snow_elev = smoothstep(42.0, 74.0, local_h + snow_noise);
        float snow_slope_ok = smoothstep(0.58, 0.22, slope);
        float snow_w = (u_biome_mode == 9) ? 0.0 : clamp(snow_elev * snow_slope_ok, 0.0, 1.0);
        vec3 snow_albedo = mix(vec3(0.78, 0.85, 0.93), vec3(0.96, 0.98, 1.00), fbm(wp * 0.15) * 0.5 + 0.5);

        float rock_blend = clamp(smoothstep(0.20, 0.42, slope) + smoothstep(48.0, 88.0, local_h) * 0.55, 0.0, 1.0);
        vec3 albedo = mix(grass_albedo, earth_albedo, (u_biome_mode == 7 ? 0.0 : w.x * 0.55));
        albedo = mix(albedo, rock_albedo, max(rock_blend, w.z));
        albedo = mix(albedo, snow_albedo, snow_w);

        float bump = fine_blade * 0.38 * (1.0 - rock_blend) + (rock_crack * 0.7 + strata * 0.3) * rock_blend;
        vec3 N = normalize(v_normal + vec3(dFdx(bump) * 0.75, dFdy(bump) * 0.75, 0.0));

        float ndotl = max(dot(N, L), 0.0);
        float wrap_ndotl = clamp((dot(N, L) + 0.22) / 1.22, 0.0, 1.0);
        float diffuse = mix(wrap_ndotl, ndotl, rock_blend);
        float hemi_t = clamp(N.z * 0.5 + 0.5, 0.0, 1.0);
        vec3 sky_amb = mix(u_horizon_color * 0.42, u_zenith_color * 0.65 + vec3(0.12, 0.16, 0.14), hemi_t);

        float fresnel = pow(1.0 - max(dot(N, V), 0.0), 3.0);
        vec3 sheen_tint = (u_biome_mode == 9) ? vec3(0.42, 0.30, 0.08) : vec3(0.24, 0.34, 0.10);
        vec3 grass_sheen = sheen_tint * fresnel * (0.25 + 0.75 * ndotl) * (1.0 - rock_blend) * (1.0 - snow_w) * 0.32;
        vec3 lit = albedo * (sky_amb * 0.78 + u_sun_color * diffuse * 1.12) + grass_sheen;

        // === STREAM VALLEY (7): Animated Crystal Alpine Brook ===
        if (u_biome_mode == 7 && w.x > 0.02) {
            float water_m = smoothstep(0.08, 0.55, w.x);
            float bank_pebble_m = smoothstep(0.02, 0.25, w.x) * (1.0 - water_m);

            // Wet river cobbles along stream banks
            float cobble = vnoise(wp * 4.2) * 0.6 + vnoise(wp * 11.0) * 0.4;
            vec3 wet_stone = mix(vec3(0.16, 0.17, 0.18), vec3(0.36, 0.35, 0.32), cobble) * 0.78;
            lit = mix(lit, wet_stone * (sky_amb + u_sun_color * ndotl), bank_pebble_m);

            // Flowing crystal stream water
            vec2 flow_uv = vec2(wp.x * 0.55, wp.y * 0.42 - u_time * 1.85);
            float rip1 = fbm(flow_uv * 1.6);
            float rip2 = fbm(flow_uv * 3.1 + vec2(3.7, -u_time * 1.1));
            float ripple = rip1 * 0.6 + rip2 * 0.4;
            vec3 wn = normalize(vec3((rip1 - 0.5) * 0.45, (rip2 - 0.5) * 0.45, 1.0));
            float w_fresnel = pow(1.0 - max(dot(wn, V), 0.0), 4.0);
            vec3 H = normalize(L + V);
            float w_spec = pow(max(dot(wn, H), 0.0), 96.0);

            // Clear turquoise-emerald alpine water over sunlit river pebbles + bubbling white bank foam
            vec3 bed_col = mix(vec3(0.06, 0.22, 0.24), vec3(0.16, 0.48, 0.46), cobble * 0.55 + ripple * 0.45);
            vec3 sky_refl = mix(u_horizon_color, u_zenith_color, 0.35);
            float edge_foam = smoothstep(0.52, 0.14, w.x) * smoothstep(0.45, 0.78, ripple);
            float rapid_foam = smoothstep(0.70, 0.88, rip2) * 0.55;
            vec3 water_col = mix(bed_col * (0.45 + 0.85 * ndotl), sky_refl, clamp(0.18 + w_fresnel * 0.75, 0.0, 0.92));
            water_col += u_sun_color * w_spec * 1.35;
            water_col = mix(water_col, vec3(0.92, 0.96, 0.99), clamp(edge_foam + rapid_foam, 0.0, 0.85));

            lit = mix(lit, water_col, water_m);
        }

        vec3 fog_col = mix(u_horizon_color, u_zenith_color, 0.22);
        if (u_biome_mode == 9) fog_col = mix(fog_col, vec3(0.82, 0.66, 0.44), 0.28);
        if (u_biome_mode == 10) fog_col = mix(fog_col, vec3(0.42, 0.56, 0.54), 0.25);
        frag_color = vec4(applyAlpineFog(lit, cam_dist, fog_col, u_biome_mode == 10 ? 420.0 : 520.0), 1.0);
        return;
    }

    // Legacy fallback (biome 0)
    float sand_ripple = sin(wp.x * 2.4 + wp.y * 1.1 + fbm(wp * 0.65) * 3.5) * 0.5 + 0.5;
    float sand_grain  = vnoise(wp * 18.0);
    vec3 sand_base = mix(vec3(0.68, 0.56, 0.34), vec3(0.82, 0.70, 0.46), sand_ripple * 0.65 + sand_grain * 0.35);

    float grass_macro = fbm(wp * 0.18);
    float grass_blade = vnoise(wp * 11.0);
    float grass_micro = vnoise(wp * 24.0);
    vec3 grass_base = mix(vec3(0.08, 0.24, 0.05), vec3(0.16, 0.38, 0.09), grass_macro * 0.7 + grass_blade * 0.3);
    grass_base *= (0.86 + 0.26 * grass_micro);

    float rock_macro = fbm(wp * 0.32);
    float rock_crack = abs(vnoise(wp * 2.4) * 2.0 - 1.0);
    float rock_speck = vnoise(wp * 15.0);
    vec3 rock_base = mix(vec3(0.11, 0.11, 0.12), vec3(0.24, 0.23, 0.21), rock_macro * 0.7 + rock_speck * 0.3);
    rock_base *= mix(0.65, 1.08, smoothstep(0.05, 0.45, rock_crack));

    vec3 albedo = sand_base * w.x + grass_base * w.y + rock_base * w.z;
    float bump = (sand_ripple * 0.35 + sand_grain * 0.2) * w.x
               + (grass_blade * 0.45) * w.y
               + (rock_crack * 0.65 + rock_speck * 0.25) * w.z;
    vec3 N = normalize(v_normal + vec3(dFdx(bump) * 0.9, dFdy(bump) * 0.9, 0.0));
    float ndotl = max(dot(N, L), 0.0);
    float hemi = 0.72 + 0.28 * clamp(N.z, 0.0, 1.0);
    vec3 lit = clamp(albedo * (u_ambient_color * hemi + u_sun_color * ndotl), vec3(0.0), vec3(0.90));
    frag_color = vec4(lit, 1.0);
}
)GLSL";

// === GPU-INSTANCED 3D GRASS / AUTUMN WHEAT / FERNS / DESERT SCRUB ===
const char* kGrassVertexShader = R"GLSL(
#version 330 core

layout(location = 0) in vec3 a_blade_pos;
layout(location = 1) in vec3 a_blade_info;

uniform mat4 u_modelview;
uniform mat4 u_projection;
uniform vec3 u_camera_pos;
uniform vec3 u_terrain_anchor;
uniform vec2 u_terrain_size;
uniform float u_terrain_cos_yaw;
uniform float u_terrain_sin_yaw;
uniform sampler2D u_terrain_map;
uniform float u_time;
uniform float u_grass_height;
uniform float u_wind_speed;
uniform float u_flower_density;
uniform float u_cell_size;
uniform int u_grid_dim;
uniform int u_biome_mode;

out float v_t;
out float v_color_var;
out float v_flower_type;
out float v_cam_dist;
out vec3 v_world_pos;
out vec3 v_terrain_normal;

float hash21(vec2 p) {
    p = fract(p * vec2(127.1, 311.7));
    p += dot(p, p + 34.23);
    return fract(p.x * p.y);
}

vec2 hash22(vec2 p) {
    return vec2(hash21(p), hash21(p + vec2(41.7, 289.3)));
}

void main()
{
    int gx = gl_InstanceID % u_grid_dim;
    int gy = gl_InstanceID / u_grid_dim;
    ivec2 cam_cell = ivec2(floor(u_camera_pos.xy / u_cell_size));
    ivec2 cell = cam_cell + ivec2(gx - u_grid_dim / 2, gy - u_grid_dim / 2);

    vec2 cell_f = vec2(cell);
    vec2 rnd = hash22(cell_f);
    vec2 world_xy = (cell_f + 0.5 + (rnd - 0.5) * 0.88) * u_cell_size;

    // Sparse thinning for Snow (6) and Desert (8) scrub tufts
    float keep_r = hash21(cell_f + vec2(307.1, 149.9));
    if ((u_biome_mode == 6 || u_biome_mode == 8) && keep_r > 0.14) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    vec2 rel = world_xy - u_terrain_anchor.xy;
    vec2 local_xy = vec2(
        rel.x * u_terrain_cos_yaw + rel.y * u_terrain_sin_yaw,
       -rel.x * u_terrain_sin_yaw + rel.y * u_terrain_cos_yaw
    );
    vec2 uv = (local_xy + u_terrain_size * 0.5) / u_terrain_size;

    if (uv.x < 0.005 || uv.x > 0.995 || uv.y < 0.005 || uv.y > 0.995) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    vec4 tdata = texture(u_terrain_map, uv);
    float ground_z = tdata.x;
    vec2 n_xy = tdata.yz;
    float n_z = sqrt(max(0.0, 1.0 - dot(n_xy, n_xy)));
    vec3 terrain_n = normalize(vec3(n_xy, n_z));
    float grass_mask = tdata.w;

    float dist = length(world_xy - u_camera_pos.xy);
    float dist_fade = smoothstep(u_cell_size * float(u_grid_dim) * 0.49, u_cell_size * float(u_grid_dim) * 0.28, dist);
    float mask_lo = (u_biome_mode == 6 || u_biome_mode == 8) ? 0.05 : 0.18;
    float mask_hi = (u_biome_mode == 6 || u_biome_mode == 8) ? 0.22 : 0.58;
    float mask_fade = smoothstep(mask_lo, mask_hi, grass_mask);
    float scale_vis = dist_fade * mask_fade;

    if (scale_vis < 0.025) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    float t = a_blade_pos.z;
    float rand_yaw = hash21(cell_f + vec2(13.1, 7.7)) * 6.2831853 + a_blade_info.x;
    float rand_h   = (0.68 + 0.68 * hash21(cell_f + vec2(59.3, 19.1))) * a_blade_info.y;
    float color_v  = hash21(cell_f + vec2(103.7, 47.9));
    float flower_r = hash21(cell_f + vec2(211.3, 91.7));

    float flower_type = 0.0;
    if (u_biome_mode != 6 && u_biome_mode != 8 && a_blade_info.z < 0.5 && flower_r < u_flower_density * 0.26) {
        float sub = fract(flower_r * 37.3);
        flower_type = (sub < 0.52) ? 1.0 : (sub < 0.84 ? 2.0 : 3.0);
    }

    float biome_h_mult = (u_biome_mode == 9) ? 1.32 : ((u_biome_mode == 6 || u_biome_mode == 8) ? 0.75 : 1.0);
    float height = u_grass_height * biome_h_mult * rand_h * scale_vis * (flower_type > 0.5 ? 1.28 : 1.0);
    float width_mult = (flower_type > 0.5 && t > 0.65) ? 2.15 : 1.0;

    float cs = cos(rand_yaw);
    float sn = sin(rand_yaw);
    vec2 tangent = vec2(cs, sn);
    vec2 bitangent = vec2(-sn, cs);

    float w_off = a_blade_pos.x * width_mult * (0.85 + 0.35 * dist / 35.0);
    float bend_arch = a_blade_pos.y * height * 0.38;

    float gust_wave = sin(world_xy.x * 0.13 + world_xy.y * 0.08 - u_time * 1.85 * u_wind_speed)
                    + 0.45 * sin(world_xy.x * 0.27 - world_xy.y * 0.19 - u_time * 2.7 * u_wind_speed);
    float flutter = sin(u_time * 4.2 * u_wind_speed + color_v * 6.2831 + a_blade_info.x) * 0.22;
    float wind_bend = (gust_wave * 0.18 + flutter * 0.08) * u_wind_speed * height * (t * t);
    vec2 wind_dir = normalize(vec2(0.84, 0.54));

    vec3 up_dir = normalize(mix(vec3(0.0, 0.0, 1.0), terrain_n, 0.42));

    vec3 wpos = vec3(world_xy, ground_z - 0.03);
    wpos += up_dir * (t * height);
    wpos.xy += tangent * w_off + bitangent * bend_arch + wind_dir * wind_bend;

    v_t = t;
    v_color_var = color_v;
    v_flower_type = flower_type;
    v_cam_dist = dist;
    v_world_pos = wpos;
    v_terrain_normal = terrain_n;

    gl_Position = u_projection * u_modelview * vec4(wpos, 1.0);
}
)GLSL";

const char* kGrassFragmentShader = R"GLSL(
#version 330 core

in float v_t;
in float v_color_var;
in float v_flower_type;
in float v_cam_dist;
in vec3 v_world_pos;
in vec3 v_terrain_normal;

uniform vec3 u_camera_pos;
uniform vec3 u_sun_dir;
uniform vec3 u_sun_color;
uniform vec3 u_zenith_color;
uniform vec3 u_horizon_color;
uniform int u_biome_mode;

out vec4 frag_color;

void main()
{
    vec3 L = normalize(u_sun_dir);
    vec3 V = normalize(u_camera_pos - v_world_pos);
    vec3 N = normalize(v_terrain_normal);

    vec3 root_col = vec3(0.04, 0.14, 0.025);
    vec3 mid_col  = mix(vec3(0.11, 0.34, 0.055), vec3(0.19, 0.45, 0.085), v_color_var);
    vec3 tip_col  = mix(vec3(0.28, 0.56, 0.11),  vec3(0.42, 0.64, 0.14),  v_color_var);
    vec3 sss_tint = vec3(0.36, 0.54, 0.10);

    if (u_biome_mode == 9) {
        // Golden Autumn Plains grass
        root_col = vec3(0.24, 0.14, 0.04);
        mid_col  = mix(vec3(0.56, 0.34, 0.08), vec3(0.72, 0.44, 0.10), v_color_var);
        tip_col  = mix(vec3(0.86, 0.64, 0.16), vec3(0.92, 0.72, 0.22), v_color_var);
        sss_tint = vec3(0.72, 0.48, 0.12);
    } else if (u_biome_mode == 10) {
        // Deep Woodland Forest ferns & meadow grass
        root_col = vec3(0.025, 0.09, 0.02);
        mid_col  = mix(vec3(0.07, 0.24, 0.05), vec3(0.13, 0.32, 0.07), v_color_var);
        tip_col  = mix(vec3(0.18, 0.40, 0.09), vec3(0.28, 0.48, 0.11), v_color_var);
    } else if (u_biome_mode == 8) {
        // Desert dry golden-sage scrub
        root_col = vec3(0.26, 0.21, 0.12);
        mid_col  = mix(vec3(0.48, 0.42, 0.24), vec3(0.58, 0.48, 0.26), v_color_var);
        tip_col  = vec3(0.74, 0.64, 0.38);
        sss_tint = vec3(0.54, 0.44, 0.20);
    } else if (u_biome_mode == 6) {
        // Frosted alpine dry winter grass tufts
        root_col = vec3(0.32, 0.36, 0.42);
        mid_col  = vec3(0.56, 0.62, 0.68);
        tip_col  = vec3(0.86, 0.92, 0.98);
        sss_tint = vec3(0.55, 0.70, 0.88);
    }

    vec3 albedo = mix(root_col, mid_col, smoothstep(0.0, 0.52, v_t));
    albedo = mix(albedo, tip_col, smoothstep(0.45, 1.0, v_t));

    bool is_flower = (v_flower_type > 0.5 && v_t > 0.70);
    if (is_flower) {
        float ft = smoothstep(0.70, 0.84, v_t);
        vec3 petal = (u_biome_mode == 9)
            ? ((v_flower_type < 1.5) ? vec3(0.92, 0.32, 0.10) : (v_flower_type < 2.5 ? vec3(0.98, 0.76, 0.14) : vec3(0.96, 0.92, 0.84)))
            : ((v_flower_type < 1.5) ? vec3(0.98, 0.98, 0.94) : (v_flower_type < 2.5 ? vec3(0.98, 0.84, 0.16) : vec3(0.56, 0.50, 0.96)));
        albedo = mix(albedo, petal, ft);
    }

    float wrap_ndotl = clamp((dot(N, L) + 0.35) / 1.35, 0.0, 1.0);
    float ao = mix(0.42, 1.0, smoothstep(0.0, 0.65, v_t));
    float sss = pow(max(dot(V, -L), 0.0), 3.0) * v_t * (is_flower ? 0.25 : 0.62);

    vec3 sky_amb = mix(u_horizon_color * 0.45, u_zenith_color * 0.65 + vec3(0.12, 0.16, 0.12), 0.55);
    vec3 lit = albedo * ao * (sky_amb * 0.78 + u_sun_color * wrap_ndotl * 1.15)
             + sss_tint * u_sun_color * sss;

    float fog_t = 1.0 - exp(-pow(v_cam_dist / 520.0, 1.55));
    fog_t = clamp(fog_t * 0.82, 0.0, 0.82);
    vec3 fog_col = mix(u_horizon_color, u_zenith_color, 0.22);
    lit = mix(lit, fog_col, fog_t);

    lit = lit / (lit + vec3(0.22)) * 1.16;
    frag_color = vec4(clamp(lit, 0.0, 1.0), 1.0);
}
)GLSL";

// === GPU-INSTANCED 3D ALPINE PINE / SPRUCE FOREST SHADERS ===
const char* kTreeVertexShader = R"GLSL(
#version 330 core

layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_normal;
layout(location = 2) in vec2 a_info; // x: 0=bark, 1=foliage; y: normalized height 0..1

uniform mat4 u_modelview;
uniform mat4 u_projection;
uniform vec3 u_camera_pos;
uniform vec3 u_terrain_anchor;
uniform vec2 u_terrain_size;
uniform float u_terrain_cos_yaw;
uniform float u_terrain_sin_yaw;
uniform sampler2D u_terrain_map;
uniform float u_time;
uniform float u_wind_speed;
uniform float u_cell_size;
uniform int u_grid_dim;

out vec3 v_normal;
out vec3 v_world_pos;
out float v_part;
out float v_ht;
out float v_tint;
out float v_cam_dist;

float hash21(vec2 p) {
    p = fract(p * vec2(127.1, 311.7));
    p += dot(p, p + 34.23);
    return fract(p.x * p.y);
}

vec2 hash22(vec2 p) {
    return vec2(hash21(p), hash21(p + vec2(41.7, 289.3)));
}

void main()
{
    int gx = gl_InstanceID % u_grid_dim;
    int gy = gl_InstanceID / u_grid_dim;
    ivec2 cam_cell = ivec2(floor(u_camera_pos.xy / u_cell_size));
    ivec2 cell = cam_cell + ivec2(gx - u_grid_dim / 2, gy - u_grid_dim / 2);

    vec2 cell_f = vec2(cell);
    vec2 rnd = hash22(cell_f);
    vec2 world_xy = (cell_f + 0.5 + (rnd - 0.5) * 0.78) * u_cell_size;

    // Map world_xy into terrain local space
    vec2 rel = world_xy - u_terrain_anchor.xy;
    vec2 local_xy = vec2(
        rel.x * u_terrain_cos_yaw + rel.y * u_terrain_sin_yaw,
       -rel.x * u_terrain_sin_yaw + rel.y * u_terrain_cos_yaw
    );

    // Keep the central >= 64x64m (72x72m margin) forest glade open and clear of trees!
    if (max(abs(local_xy.x), abs(local_xy.y)) < 36.5) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    vec2 uv = (local_xy + u_terrain_size * 0.5) / u_terrain_size;
    if (uv.x < 0.01 || uv.x > 0.99 || uv.y < 0.01 || uv.y > 0.99) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    vec4 tdata = texture(u_terrain_map, uv);
    float ground_z = tdata.x;
    float grass_mask = tdata.w;
    if (grass_mask < 0.25) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    float dist = length(world_xy - u_camera_pos.xy);
    float dist_fade = smoothstep(u_cell_size * float(u_grid_dim) * 0.49, u_cell_size * float(u_grid_dim) * 0.34, dist);
    if (dist_fade < 0.05) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    float yaw = hash21(cell_f + vec2(17.3, 9.1)) * 6.2831853;
    float scale_h = (0.78 + 0.72 * hash21(cell_f + vec2(61.7, 29.3))) * dist_fade;
    float scale_w = (0.82 + 0.40 * hash21(cell_f + vec2(83.1, 47.7))) * dist_fade;
    float cs = cos(yaw);
    float sn = sin(yaw);

    vec3 lp = vec3(a_pos.x * scale_w, a_pos.y * scale_w, a_pos.z * scale_h);
    vec3 rp = vec3(lp.x * cs - lp.y * sn, lp.x * sn + lp.y * cs, lp.z);
    vec3 rn = normalize(vec3(a_normal.x * cs - a_normal.y * sn, a_normal.x * sn + a_normal.y * cs, a_normal.z));

    // Gentle breeze sway in upper pine canopy
    float sway = sin(u_time * 1.4 * max(u_wind_speed, 0.2) + world_xy.x * 0.09 + world_xy.y * 0.07) * 0.22 * u_wind_speed * (a_info.y * a_info.y);
    rp.xy += vec2(0.84, 0.54) * sway;

    vec3 wpos = vec3(world_xy.x + rp.x, world_xy.y + rp.y, ground_z - 0.35 + rp.z);
    v_normal = rn;
    v_world_pos = wpos;
    v_part = a_info.x;
    v_ht = a_info.y;
    v_tint = hash21(cell_f + vec2(131.9, 73.3));
    v_cam_dist = dist;

    gl_Position = u_projection * u_modelview * vec4(wpos, 1.0);
}
)GLSL";

const char* kTreeFragmentShader = R"GLSL(
#version 330 core

in vec3 v_normal;
in vec3 v_world_pos;
in float v_part;
in float v_ht;
in float v_tint;
in float v_cam_dist;

uniform vec3 u_sun_dir;
uniform vec3 u_sun_color;
uniform vec3 u_zenith_color;
uniform vec3 u_horizon_color;

out vec4 frag_color;

void main()
{
    vec3 N = normalize(v_normal);
    vec3 L = normalize(u_sun_dir);
    float ndotl = clamp((dot(N, L) + 0.25) / 1.25, 0.0, 1.0);

    vec3 albedo;
    if (v_part < 0.5) {
        // Dark pine bark
        albedo = mix(vec3(0.14, 0.09, 0.06), vec3(0.24, 0.16, 0.10), v_tint);
    } else {
        // Layered alpine spruce/pine foliage (deep shaded base -> sunlit emerald crown)
        vec3 base_pine = mix(vec3(0.03, 0.11, 0.04), vec3(0.05, 0.16, 0.05), v_tint);
        vec3 top_pine  = mix(vec3(0.08, 0.24, 0.07), vec3(0.14, 0.32, 0.09), v_tint);
        albedo = mix(base_pine, top_pine, smoothstep(0.15, 0.95, v_ht));
    }

    float ao = mix(0.45, 1.0, smoothstep(0.0, 0.75, v_ht));
    vec3 sky_amb = mix(u_horizon_color * 0.40, u_zenith_color * 0.62 + vec3(0.08, 0.12, 0.10), 0.5);
    vec3 lit = albedo * ao * (sky_amb * 0.75 + u_sun_color * ndotl * 1.15);

    float fog_t = 1.0 - exp(-pow(v_cam_dist / 420.0, 1.55));
    fog_t = clamp(fog_t * 0.84, 0.0, 0.84);
    vec3 fog_col = mix(mix(u_horizon_color, u_zenith_color, 0.22), vec3(0.42, 0.56, 0.54), 0.25);
    lit = mix(lit, fog_col, fog_t);
    lit = lit / (lit + vec3(0.22)) * 1.16;
    frag_color = vec4(clamp(lit, 0.0, 1.0), 1.0);
}
)GLSL";

struct GrassBladeVertex {
    float x, y, t;
    float angle, h_mult, blade_idx;
};

struct TreeVertex {
    float x, y, z;
    float nx, ny, nz;
    float part, ht;
};

struct TerrainGpuMesh {
    GLuint vao = 0;
    GLuint vbo = 0;
    GLuint ebo = 0;
    GLuint height_tex = 0;
    GLsizei index_count = 0;
};

struct TerrainGlState {
    GLuint program = 0;
    bool attempted_init = false;
    GLint u_modelview = -1;
    GLint u_projection = -1;
    GLint u_camera_pos = -1;
    GLint u_sun_dir = -1;
    GLint u_sun_color = -1;
    GLint u_ambient_color = -1;
    GLint u_zenith_color = -1;
    GLint u_horizon_color = -1;
    GLint u_time = -1;
    GLint u_anchor_z = -1;
    GLint u_wind_speed = -1;
    GLint u_flower_density = -1;
    GLint u_biome_mode = -1;

    // 3D Instanced Grass resources
    GLuint grass_program = 0;
    bool attempted_grass_init = false;
    GLuint grass_vao = 0;
    GLuint grass_vbo = 0;
    GLuint grass_ebo = 0;
    GLsizei grass_index_count = 0;
    GLint g_modelview = -1;
    GLint g_projection = -1;
    GLint g_camera_pos = -1;
    GLint g_terrain_anchor = -1;
    GLint g_terrain_size = -1;
    GLint g_terrain_cos_yaw = -1;
    GLint g_terrain_sin_yaw = -1;
    GLint g_terrain_map = -1;
    GLint g_time = -1;
    GLint g_grass_height = -1;
    GLint g_wind_speed = -1;
    GLint g_flower_density = -1;
    GLint g_cell_size = -1;
    GLint g_grid_dim = -1;
    GLint g_biome_mode = -1;
    GLint g_sun_dir = -1;
    GLint g_sun_color = -1;
    GLint g_zenith_color = -1;
    GLint g_horizon_color = -1;

    // 3D Instanced Alpine Pine Forest resources
    GLuint tree_program = 0;
    bool attempted_tree_init = false;
    GLuint tree_vao = 0;
    GLuint tree_vbo = 0;
    GLuint tree_ebo = 0;
    GLsizei tree_index_count = 0;
    GLint t_modelview = -1;
    GLint t_projection = -1;
    GLint t_camera_pos = -1;
    GLint t_terrain_anchor = -1;
    GLint t_terrain_size = -1;
    GLint t_terrain_cos_yaw = -1;
    GLint t_terrain_sin_yaw = -1;
    GLint t_terrain_map = -1;
    GLint t_time = -1;
    GLint t_wind_speed = -1;
    GLint t_cell_size = -1;
    GLint t_grid_dim = -1;
    GLint t_sun_dir = -1;
    GLint t_sun_color = -1;
    GLint t_zenith_color = -1;
    GLint t_horizon_color = -1;

    // Live tuning & environment
    int biome_mode = 0;
    float grass_height = 0.44f;
    float wind_speed = 1.0f;
    float flower_density = 0.40f;
    float slope_intensity = 1.0f;
    float zenith_rgb[3] = {0.08f, 0.26f, 0.58f};
    float horizon_rgb[3] = {0.42f, 0.62f, 0.78f};
    float sun_rgb[3] = {1.0f, 0.95f, 0.86f};
    float sun_dir[3] = {0.45f, 0.35f, 0.82f};
    bool has_custom_env = false;

    std::unordered_map<std::string, TerrainGpuMesh> meshes;
};

TerrainGlState& terrainGl() {
    static TerrainGlState st;
    return st;
}

GLuint compileTerrainStage(GLenum type, const char* src, const char* label) {
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, nullptr);
    glCompileShader(sh);
    GLint ok = GL_FALSE;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024] = {};
        glGetShaderInfoLog(sh, sizeof(log) - 1, nullptr, log);
        LL_WARNS("InRealm") << "Terrain shader compile failed (" << label << "): " << log << LL_ENDL;
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

bool ensureTerrainProgram() {
    TerrainGlState& st = terrainGl();
    if (st.program != 0) return true;
    if (st.attempted_init) return false;
    st.attempted_init = true;

    GLuint vs = compileTerrainStage(GL_VERTEX_SHADER, kTerrainVertexShader, "TerrainVS");
    GLuint fs = compileTerrainStage(GL_FRAGMENT_SHADER, kTerrainFragmentShader, "TerrainFS");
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

    GLint linked = GL_FALSE;
    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[1024] = {};
        glGetProgramInfoLog(prog, sizeof(log) - 1, nullptr, log);
        LL_WARNS("InRealm") << "Terrain shader link failed: " << log << LL_ENDL;
        glDeleteProgram(prog);
        return false;
    }

    st.program = prog;
    st.u_modelview      = glGetUniformLocation(prog, "u_modelview");
    st.u_projection     = glGetUniformLocation(prog, "u_projection");
    st.u_camera_pos     = glGetUniformLocation(prog, "u_camera_pos");
    st.u_sun_dir        = glGetUniformLocation(prog, "u_sun_dir");
    st.u_sun_color      = glGetUniformLocation(prog, "u_sun_color");
    st.u_ambient_color  = glGetUniformLocation(prog, "u_ambient_color");
    st.u_zenith_color   = glGetUniformLocation(prog, "u_zenith_color");
    st.u_horizon_color  = glGetUniformLocation(prog, "u_horizon_color");
    st.u_time           = glGetUniformLocation(prog, "u_time");
    st.u_anchor_z       = glGetUniformLocation(prog, "u_anchor_z");
    st.u_wind_speed     = glGetUniformLocation(prog, "u_wind_speed");
    st.u_flower_density = glGetUniformLocation(prog, "u_flower_density");
    st.u_biome_mode     = glGetUniformLocation(prog, "u_biome_mode");
    return true;
}

bool ensureGrassProgram() {
    TerrainGlState& st = terrainGl();
    if (st.grass_program != 0 && st.grass_vao != 0) return true;
    if (st.attempted_grass_init) return false;
    st.attempted_grass_init = true;

    GLuint vs = compileTerrainStage(GL_VERTEX_SHADER, kGrassVertexShader, "GrassVS");
    GLuint fs = compileTerrainStage(GL_FRAGMENT_SHADER, kGrassFragmentShader, "GrassFS");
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

    GLint linked = GL_FALSE;
    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[1024] = {};
        glGetProgramInfoLog(prog, sizeof(log) - 1, nullptr, log);
        LL_WARNS("InRealm") << "Grass shader link failed: " << log << LL_ENDL;
        glDeleteProgram(prog);
        return false;
    }

    st.grass_program     = prog;
    st.g_modelview       = glGetUniformLocation(prog, "u_modelview");
    st.g_projection      = glGetUniformLocation(prog, "u_projection");
    st.g_camera_pos      = glGetUniformLocation(prog, "u_camera_pos");
    st.g_terrain_anchor  = glGetUniformLocation(prog, "u_terrain_anchor");
    st.g_terrain_size    = glGetUniformLocation(prog, "u_terrain_size");
    st.g_terrain_cos_yaw = glGetUniformLocation(prog, "u_terrain_cos_yaw");
    st.g_terrain_sin_yaw = glGetUniformLocation(prog, "u_terrain_sin_yaw");
    st.g_terrain_map     = glGetUniformLocation(prog, "u_terrain_map");
    st.g_time            = glGetUniformLocation(prog, "u_time");
    st.g_grass_height    = glGetUniformLocation(prog, "u_grass_height");
    st.g_wind_speed      = glGetUniformLocation(prog, "u_wind_speed");
    st.g_flower_density  = glGetUniformLocation(prog, "u_flower_density");
    st.g_cell_size       = glGetUniformLocation(prog, "u_cell_size");
    st.g_grid_dim        = glGetUniformLocation(prog, "u_grid_dim");
    st.g_biome_mode      = glGetUniformLocation(prog, "u_biome_mode");
    st.g_sun_dir         = glGetUniformLocation(prog, "u_sun_dir");
    st.g_sun_color       = glGetUniformLocation(prog, "u_sun_color");
    st.g_zenith_color    = glGetUniformLocation(prog, "u_zenith_color");
    st.g_horizon_color   = glGetUniformLocation(prog, "u_horizon_color");

    std::vector<GrassBladeVertex> verts;
    std::vector<uint16_t> idx;
    const float blade_angles[3] = {0.0f, 2.094395f, 4.188790f};
    const float blade_hmults[3] = {1.08f, 0.92f, 0.84f};
    const float half_w_base = 0.042f;

    for (int b = 0; b < 3; ++b) {
        const uint16_t base_v = static_cast<uint16_t>(verts.size());
        const float ang = blade_angles[b];
        const float hm = blade_hmults[b];
        const float bi = static_cast<float>(b);

        const float ts[3]  = {0.0f, 0.34f, 0.68f};
        const float ws[3]  = {1.0f, 0.78f, 0.44f};
        const float cur[3] = {0.0f, 0.14f, 0.48f};

        for (int r = 0; r < 3; ++r) {
            verts.push_back({-half_w_base * ws[r], cur[r], ts[r], ang, hm, bi});
            verts.push_back({ half_w_base * ws[r], cur[r], ts[r], ang, hm, bi});
        }
        verts.push_back({0.0f, 1.0f, 1.0f, ang, hm, bi});

        idx.push_back(base_v + 0); idx.push_back(base_v + 1); idx.push_back(base_v + 2);
        idx.push_back(base_v + 1); idx.push_back(base_v + 3); idx.push_back(base_v + 2);
        idx.push_back(base_v + 2); idx.push_back(base_v + 3); idx.push_back(base_v + 4);
        idx.push_back(base_v + 3); idx.push_back(base_v + 5); idx.push_back(base_v + 4);
        idx.push_back(base_v + 4); idx.push_back(base_v + 5); idx.push_back(base_v + 6);
    }

    GLint prev_vao = 0, prev_ab = 0, prev_eb = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_ab);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prev_eb);

    glGenVertexArrays(1, &st.grass_vao);
    glBindVertexArray(st.grass_vao);

    glGenBuffers(1, &st.grass_vbo);
    glBindBuffer(GL_ARRAY_BUFFER, st.grass_vbo);
    glBufferData(GL_ARRAY_BUFFER, verts.size() * sizeof(GrassBladeVertex), verts.data(), GL_STATIC_DRAW);

    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(GrassBladeVertex), reinterpret_cast<void*>(0));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(GrassBladeVertex), reinterpret_cast<void*>(3 * sizeof(float)));

    glGenBuffers(1, &st.grass_ebo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, st.grass_ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, idx.size() * sizeof(uint16_t), idx.data(), GL_STATIC_DRAW);
    st.grass_index_count = static_cast<GLsizei>(idx.size());

    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prev_ab));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(prev_eb));
    return true;
}

bool ensureTreeProgram() {
    TerrainGlState& st = terrainGl();
    if (st.tree_program != 0 && st.tree_vao != 0) return true;
    if (st.attempted_tree_init) return false;
    st.attempted_tree_init = true;

    GLuint vs = compileTerrainStage(GL_VERTEX_SHADER, kTreeVertexShader, "TreeVS");
    GLuint fs = compileTerrainStage(GL_FRAGMENT_SHADER, kTreeFragmentShader, "TreeFS");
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

    GLint linked = GL_FALSE;
    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[1024] = {};
        glGetProgramInfoLog(prog, sizeof(log) - 1, nullptr, log);
        LL_WARNS("InRealm") << "Tree shader link failed: " << log << LL_ENDL;
        glDeleteProgram(prog);
        return false;
    }

    st.tree_program      = prog;
    st.t_modelview       = glGetUniformLocation(prog, "u_modelview");
    st.t_projection      = glGetUniformLocation(prog, "u_projection");
    st.t_camera_pos      = glGetUniformLocation(prog, "u_camera_pos");
    st.t_terrain_anchor  = glGetUniformLocation(prog, "u_terrain_anchor");
    st.t_terrain_size    = glGetUniformLocation(prog, "u_terrain_size");
    st.t_terrain_cos_yaw = glGetUniformLocation(prog, "u_terrain_cos_yaw");
    st.t_terrain_sin_yaw = glGetUniformLocation(prog, "u_terrain_sin_yaw");
    st.t_terrain_map     = glGetUniformLocation(prog, "u_terrain_map");
    st.t_time            = glGetUniformLocation(prog, "u_time");
    st.t_wind_speed      = glGetUniformLocation(prog, "u_wind_speed");
    st.t_cell_size       = glGetUniformLocation(prog, "u_cell_size");
    st.t_grid_dim        = glGetUniformLocation(prog, "u_grid_dim");
    st.t_sun_dir         = glGetUniformLocation(prog, "u_sun_dir");
    st.t_sun_color       = glGetUniformLocation(prog, "u_sun_color");
    st.t_zenith_color    = glGetUniformLocation(prog, "u_zenith_color");
    st.t_horizon_color   = glGetUniformLocation(prog, "u_horizon_color");

    // Build 3-tier Alpine Pine Tree mesh (trunk + 3 conical bough layers)
    std::vector<TreeVertex> verts;
    std::vector<uint16_t> idx;
    constexpr float kTwoPi = 6.283185307f;
    constexpr float kMaxH = 11.2f;

    // Trunk (5-sided tapered cylinder)
    {
        constexpr int kSegs = 5;
        const uint16_t base_v = static_cast<uint16_t>(verts.size());
        for (int i = 0; i < kSegs; ++i) {
            float a = kTwoPi * static_cast<float>(i) / static_cast<float>(kSegs);
            float c = std::cos(a), s = std::sin(a);
            verts.push_back({c * 0.30f, s * 0.30f, 0.0f,  c, s, 0.0f, 0.0f, 0.0f});
            verts.push_back({c * 0.16f, s * 0.16f, 3.2f,  c, s, 0.0f, 0.0f, 3.2f / kMaxH});
        }
        for (int i = 0; i < kSegs; ++i) {
            int j = (i + 1) % kSegs;
            uint16_t b0 = base_v + static_cast<uint16_t>(i * 2);
            uint16_t t0 = b0 + 1;
            uint16_t b1 = base_v + static_cast<uint16_t>(j * 2);
            uint16_t t1 = b1 + 1;
            idx.push_back(b0); idx.push_back(b1); idx.push_back(t0);
            idx.push_back(b1); idx.push_back(t1); idx.push_back(t0);
        }
    }

    // 3 conical pine bough tiers
    struct ConeTier { float z0, z1, r, phase; };
    const ConeTier tiers[3] = {
        {2.2f,  6.2f,  2.75f, 0.0f},
        {4.6f,  8.8f,  2.15f, 0.52f},
        {7.0f, 11.2f,  1.38f, 1.04f},
    };
    for (const auto& tr : tiers) {
        constexpr int kSegs = 6;
        const uint16_t apex_v = static_cast<uint16_t>(verts.size());
        verts.push_back({0.0f, 0.0f, tr.z1, 0.0f, 0.0f, 1.0f, 1.0f, tr.z1 / kMaxH});
        const uint16_t ring_v = static_cast<uint16_t>(verts.size());
        for (int i = 0; i < kSegs; ++i) {
            float a = tr.phase + kTwoPi * static_cast<float>(i) / static_cast<float>(kSegs);
            float c = std::cos(a), s = std::sin(a);
            verts.push_back({c * tr.r, s * tr.r, tr.z0, c * 0.85f, s * 0.85f, 0.52f, 1.0f, tr.z0 / kMaxH});
        }
        for (int i = 0; i < kSegs; ++i) {
            int j = (i + 1) % kSegs;
            idx.push_back(apex_v);
            idx.push_back(ring_v + static_cast<uint16_t>(i));
            idx.push_back(ring_v + static_cast<uint16_t>(j));
        }
    }

    GLint prev_vao = 0, prev_ab = 0, prev_eb = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_ab);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prev_eb);

    glGenVertexArrays(1, &st.tree_vao);
    glBindVertexArray(st.tree_vao);

    glGenBuffers(1, &st.tree_vbo);
    glBindBuffer(GL_ARRAY_BUFFER, st.tree_vbo);
    glBufferData(GL_ARRAY_BUFFER, verts.size() * sizeof(TreeVertex), verts.data(), GL_STATIC_DRAW);

    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(TreeVertex), reinterpret_cast<void*>(0));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(TreeVertex), reinterpret_cast<void*>(3 * sizeof(float)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(TreeVertex), reinterpret_cast<void*>(6 * sizeof(float)));

    glGenBuffers(1, &st.tree_ebo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, st.tree_ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, idx.size() * sizeof(uint16_t), idx.data(), GL_STATIC_DRAW);
    st.tree_index_count = static_cast<GLsizei>(idx.size());

    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prev_ab));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(prev_eb));
    return true;
}

void destroyGpuMesh(TerrainGpuMesh& gm) {
    if (gm.vao)        { glDeleteVertexArrays(1, &gm.vao); gm.vao = 0; }
    if (gm.vbo)        { glDeleteBuffers(1, &gm.vbo); gm.vbo = 0; }
    if (gm.ebo)        { glDeleteBuffers(1, &gm.ebo); gm.ebo = 0; }
    if (gm.height_tex) { glDeleteTextures(1, &gm.height_tex); gm.height_tex = 0; }
    gm.index_count = 0;
}

void uploadGpuMesh(const BuiltTerrainMesh& mesh) {
    if (mesh.vertices.empty() || mesh.indices.empty()) return;
    TerrainGlState& st = terrainGl();
    auto& gm = st.meshes[mesh.scene_id];
    destroyGpuMesh(gm);

    GLint prev_vao = 0, prev_ab = 0, prev_eb = 0, prev_tex = 0, prev_active = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_ab);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prev_eb);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);

    glGenVertexArrays(1, &gm.vao);
    glBindVertexArray(gm.vao);

    glGenBuffers(1, &gm.vbo);
    glBindBuffer(GL_ARRAY_BUFFER, gm.vbo);
    glBufferData(GL_ARRAY_BUFFER, mesh.vertices.size() * sizeof(TerrainVertex), mesh.vertices.data(), GL_STATIC_DRAW);

    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(TerrainVertex), reinterpret_cast<void*>(offsetof(TerrainVertex, position)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(TerrainVertex), reinterpret_cast<void*>(offsetof(TerrainVertex, normal)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(TerrainVertex), reinterpret_cast<void*>(offsetof(TerrainVertex, uv)));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, sizeof(TerrainVertex), reinterpret_cast<void*>(offsetof(TerrainVertex, material_weights)));

    glGenBuffers(1, &gm.ebo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gm.ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, mesh.indices.size() * sizeof(uint32_t), mesh.indices.data(), GL_STATIC_DRAW);
    gm.index_count = static_cast<GLsizei>(mesh.indices.size());

    if (mesh.grid_width >= 2 && mesh.grid_height >= 2 &&
        mesh.height_normal_mask_rgba.size() == static_cast<size_t>(mesh.grid_width) * mesh.grid_height * 4) {
        glActiveTexture(GL_TEXTURE0);
        glGenTextures(1, &gm.height_tex);
        glBindTexture(GL_TEXTURE_2D, gm.height_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F,
                     static_cast<GLsizei>(mesh.grid_width),
                     static_cast<GLsizei>(mesh.grid_height),
                     0, GL_RGBA, GL_FLOAT,
                     mesh.height_normal_mask_rgba.data());
    }

    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prev_ab));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(prev_eb));
    glActiveTexture(static_cast<GLenum>(prev_active));
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_tex));
}

} // namespace

void InRealmTerrainRenderer::upsertLayer(const TerrainLayerSpec& spec) {
    BuiltTerrainMesh mesh = buildTerrainMesh(spec);
    if (ensureTerrainProgram()) {
        uploadGpuMesh(mesh);
    }
    for (auto& existing : built_layers_) {
        if (existing.scene_id == spec.scene_id) {
            existing = std::move(mesh);
            return;
        }
    }
    built_layers_.push_back(std::move(mesh));
}

void InRealmTerrainRenderer::removeLayer(const std::string& scene_id) {
    auto it = terrainGl().meshes.find(scene_id);
    if (it != terrainGl().meshes.end()) {
        destroyGpuMesh(it->second);
        terrainGl().meshes.erase(it);
    }
    built_layers_.erase(
        std::remove_if(built_layers_.begin(), built_layers_.end(),
                       [&](const BuiltTerrainMesh& m) { return m.scene_id == scene_id; }),
        built_layers_.end()
    );
}

void InRealmTerrainRenderer::clearAll() {
    for (auto& kv : terrainGl().meshes) {
        destroyGpuMesh(kv.second);
    }
    terrainGl().meshes.clear();
    built_layers_.clear();
}

void InRealmTerrainRenderer::renderAllLayers(const std::array<float, 3>& camera_pos, double elapsed_seconds) {
    if (built_layers_.empty() || !ensureTerrainProgram()) {
        return;
    }

    TerrainGlState& st = terrainGl();
    for (const auto& layer : built_layers_) {
        if (st.meshes.find(layer.scene_id) == st.meshes.end()) {
            uploadGpuMesh(layer);
        }
    }

    LLGLState blend_state(GL_BLEND, GL_FALSE);
    LLGLState cull_state(GL_CULL_FACE, GL_FALSE);
    LLGLDepthTest depth_test(GL_TRUE, GL_TRUE, GL_LEQUAL);
    gGL.setColorMask(true, false);

    LLVector3 sun_dir(0.45f, 0.35f, 0.82f);
    LLColor4 sun_diffuse(1.0f, 0.96f, 0.90f, 1.0f);
    LLColor4 ambient(0.38f, 0.42f, 0.48f, 1.0f);
    if (st.has_custom_env) {
        sun_dir.setVec(st.sun_dir[0], st.sun_dir[1], st.sun_dir[2]);
        sun_diffuse.setVec(st.sun_rgb[0], st.sun_rgb[1], st.sun_rgb[2], 1.0f);
        ambient.setVec(
            st.horizon_rgb[0] * 0.65f + st.zenith_rgb[0] * 0.35f,
            st.horizon_rgb[1] * 0.65f + st.zenith_rgb[1] * 0.35f,
            st.horizon_rgb[2] * 0.65f + st.zenith_rgb[2] * 0.35f,
            1.0f);
    } else if (LLSettingsSky::ptr_t sky = LLEnvironment::instance().getCurrentSky()) {
        sun_dir = sky->getSunDirection();
        sun_diffuse = LLColor4(sky->getSunDiffuse(), 1.0f);
        ambient = sky->getTotalAmbient();
    }
    if (sun_dir.magVecSquared() > 1e-6f) {
        sun_dir.normVec();
    } else {
        sun_dir.setVec(0.45f, 0.35f, 0.82f);
        sun_dir.normVec();
    }

    const float sun_r = std::clamp(sun_diffuse.mV[VRED] * 0.92f, 0.35f, 1.05f);
    const float sun_g = std::clamp(sun_diffuse.mV[VGREEN] * 0.92f, 0.32f, 1.00f);
    const float sun_b = std::clamp(sun_diffuse.mV[VBLUE] * 0.92f, 0.28f, 0.96f);
    const float t_sec = static_cast<float>(std::fmod(elapsed_seconds, 10000.0));

    gGL.flush();
    GLint prev_prog = 0, prev_vao = 0, prev_ab = 0, prev_eb = 0, prev_active = 0, prev_tex0 = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_ab);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prev_eb);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex0);

    // 1. Render Terrain Surface Meshes
    glUseProgram(st.program);
    glUniformMatrix4fv(st.u_modelview, 1, GL_FALSE, gGLModelView);
    glUniformMatrix4fv(st.u_projection, 1, GL_FALSE, gGLProjection);
    glUniform3f(st.u_camera_pos, camera_pos[0], camera_pos[1], camera_pos[2]);
    glUniform3f(st.u_sun_dir, sun_dir.mV[VX], sun_dir.mV[VY], sun_dir.mV[VZ]);
    glUniform3f(st.u_sun_color, sun_r, sun_g, sun_b);
    glUniform3f(st.u_ambient_color,
                std::clamp(ambient.mV[VRED] * 0.42f, 0.18f, 0.46f),
                std::clamp(ambient.mV[VGREEN] * 0.42f, 0.18f, 0.46f),
                std::clamp(ambient.mV[VBLUE] * 0.42f, 0.20f, 0.50f));
    glUniform3f(st.u_zenith_color, st.zenith_rgb[0], st.zenith_rgb[1], st.zenith_rgb[2]);
    glUniform3f(st.u_horizon_color, st.horizon_rgb[0], st.horizon_rgb[1], st.horizon_rgb[2]);
    glUniform1f(st.u_time, t_sec);
    glUniform1f(st.u_wind_speed, st.wind_speed);
    glUniform1f(st.u_flower_density, st.flower_density);
    glUniform1i(st.u_biome_mode, st.biome_mode);

    for (const auto& layer : built_layers_) {
        auto it = st.meshes.find(layer.scene_id);
        if (it == st.meshes.end() || it->second.index_count <= 0) {
            continue;
        }
        glUniform1f(st.u_anchor_z, layer.anchor_position[2]);
        glBindVertexArray(it->second.vao);
        glDrawElements(GL_TRIANGLES, it->second.index_count, GL_UNSIGNED_INT, nullptr);
    }

    // 2. Render GPU-Instanced 3D Grass / Autumn Wheat / Ferns / Sparse Desert/Snow Scrub
    const bool draw_3d_grass = (st.biome_mode == 1 || (st.biome_mode >= 4 && st.biome_mode <= 10))
                            && st.grass_height > 0.05f
                            && glDrawElementsInstanced != nullptr
                            && ensureGrassProgram();
    if (draw_3d_grass) {
        constexpr int kGrassGridDim = 176;
        constexpr float kGrassCellSize = 0.72f;

        glUseProgram(st.grass_program);
        glUniformMatrix4fv(st.g_modelview, 1, GL_FALSE, gGLModelView);
        glUniformMatrix4fv(st.g_projection, 1, GL_FALSE, gGLProjection);
        glUniform3f(st.g_camera_pos, camera_pos[0], camera_pos[1], camera_pos[2]);
        glUniform1f(st.g_time, t_sec);
        glUniform1f(st.g_grass_height, st.grass_height);
        glUniform1f(st.g_wind_speed, st.wind_speed);
        glUniform1f(st.g_flower_density, st.flower_density);
        glUniform1f(st.g_cell_size, kGrassCellSize);
        glUniform1i(st.g_grid_dim, kGrassGridDim);
        glUniform1i(st.g_biome_mode, st.biome_mode);
        glUniform3f(st.g_sun_dir, sun_dir.mV[VX], sun_dir.mV[VY], sun_dir.mV[VZ]);
        glUniform3f(st.g_sun_color, sun_r, sun_g, sun_b);
        glUniform3f(st.g_zenith_color, st.zenith_rgb[0], st.zenith_rgb[1], st.zenith_rgb[2]);
        glUniform3f(st.g_horizon_color, st.horizon_rgb[0], st.horizon_rgb[1], st.horizon_rgb[2]);
        glUniform1i(st.g_terrain_map, 0);

        glBindVertexArray(st.grass_vao);
        glActiveTexture(GL_TEXTURE0);

        for (const auto& layer : built_layers_) {
            auto it = st.meshes.find(layer.scene_id);
            if (it == st.meshes.end() || it->second.height_tex == 0) {
                continue;
            }
            glBindTexture(GL_TEXTURE_2D, it->second.height_tex);
            glUniform3f(st.g_terrain_anchor, layer.anchor_position[0], layer.anchor_position[1], layer.anchor_position[2]);
            glUniform2f(st.g_terrain_size, layer.size_meters[0], layer.size_meters[1]);
            glUniform1f(st.g_terrain_cos_yaw, std::cos(layer.rotation_yaw_rad));
            glUniform1f(st.g_terrain_sin_yaw, std::sin(layer.rotation_yaw_rad));
            glDrawElementsInstanced(
                GL_TRIANGLES,
                st.grass_index_count,
                GL_UNSIGNED_SHORT,
                nullptr,
                kGrassGridDim * kGrassGridDim
            );
        }
    }

    // 3. Render GPU-Instanced 3D Alpine Pine Forest (Forest Glade biome = 10)
    if (st.biome_mode == 10 && glDrawElementsInstanced != nullptr && ensureTreeProgram()) {
        constexpr int kTreeGridDim = 44; // 44x44 = 1,936 alpine pine trees surrounding the 68x68m glade
        constexpr float kTreeCellSize = 7.6f;

        glUseProgram(st.tree_program);
        glUniformMatrix4fv(st.t_modelview, 1, GL_FALSE, gGLModelView);
        glUniformMatrix4fv(st.t_projection, 1, GL_FALSE, gGLProjection);
        glUniform3f(st.t_camera_pos, camera_pos[0], camera_pos[1], camera_pos[2]);
        glUniform1f(st.t_time, t_sec);
        glUniform1f(st.t_wind_speed, st.wind_speed);
        glUniform1f(st.t_cell_size, kTreeCellSize);
        glUniform1i(st.t_grid_dim, kTreeGridDim);
        glUniform3f(st.t_sun_dir, sun_dir.mV[VX], sun_dir.mV[VY], sun_dir.mV[VZ]);
        glUniform3f(st.t_sun_color, sun_r, sun_g, sun_b);
        glUniform3f(st.t_zenith_color, st.zenith_rgb[0], st.zenith_rgb[1], st.zenith_rgb[2]);
        glUniform3f(st.t_horizon_color, st.horizon_rgb[0], st.horizon_rgb[1], st.horizon_rgb[2]);
        glUniform1i(st.t_terrain_map, 0);

        glBindVertexArray(st.tree_vao);
        glActiveTexture(GL_TEXTURE0);

        for (const auto& layer : built_layers_) {
            auto it = st.meshes.find(layer.scene_id);
            if (it == st.meshes.end() || it->second.height_tex == 0) {
                continue;
            }
            glBindTexture(GL_TEXTURE_2D, it->second.height_tex);
            glUniform3f(st.t_terrain_anchor, layer.anchor_position[0], layer.anchor_position[1], layer.anchor_position[2]);
            glUniform2f(st.t_terrain_size, layer.size_meters[0], layer.size_meters[1]);
            glUniform1f(st.t_terrain_cos_yaw, std::cos(layer.rotation_yaw_rad));
            glUniform1f(st.t_terrain_sin_yaw, std::sin(layer.rotation_yaw_rad));
            glDrawElementsInstanced(
                GL_TRIANGLES,
                st.tree_index_count,
                GL_UNSIGNED_SHORT,
                nullptr,
                kTreeGridDim * kTreeGridDim
            );
        }
    }

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_tex0));
    glActiveTexture(static_cast<GLenum>(prev_active));
    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prev_ab));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(prev_eb));
    glUseProgram(static_cast<GLuint>(prev_prog));
    gGL.setColorMask(true, true);
}

void setInRealmGroundBiome(int biome_mode) {
    terrainGl().biome_mode = std::clamp(biome_mode, 0, 10);
}

int getInRealmGroundBiome() {
    return terrainGl().biome_mode;
}

void setLiveTerrainEnvironment(
    const float zenith[3],
    const float horizon[3],
    const float sun_col[3],
    const float sun_dir[3])
{
    TerrainGlState& st = terrainGl();
    for (int i = 0; i < 3; ++i) {
        st.zenith_rgb[i]  = zenith[i];
        st.horizon_rgb[i] = horizon[i];
        st.sun_rgb[i]     = sun_col[i];
        st.sun_dir[i]     = sun_dir[i];
    }
    st.has_custom_env = true;
}

void setLiveGrassHeight(float h) {
    terrainGl().grass_height = std::clamp(h, 0.0f, 1.5f);
}

float getLiveGrassHeight() {
    return terrainGl().grass_height;
}

void setLiveGrassWind(float w) {
    terrainGl().wind_speed = std::clamp(w, 0.0f, 3.0f);
}

float getLiveGrassWind() {
    return terrainGl().wind_speed;
}

void setLiveFlowerDensity(float f) {
    terrainGl().flower_density = std::clamp(f, 0.0f, 1.0f);
}

float getLiveFlowerDensity() {
    return terrainGl().flower_density;
}

void setLiveSlopeIntensity(float s) {
    terrainGl().slope_intensity = std::clamp(s, 0.0f, 2.0f);
}

float getLiveSlopeIntensity() {
    return terrainGl().slope_intensity;
}

} // namespace hybridworld::inrealm
