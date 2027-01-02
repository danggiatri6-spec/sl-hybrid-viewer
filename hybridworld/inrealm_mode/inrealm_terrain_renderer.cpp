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
    return 58.0f + 26.0f * std::sin(ly * 0.010f + 0.35f) + 10.0f * std::sin(ly * 0.023f - 1.0f);
}

inline float streamHalfWidth(float ly) {
    return 15.5f + 4.5f * std::sin(ly * 0.014f + 0.7f); // 31m..40m wide grand alpine river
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
                // Grand Green Creek Valley (溪谷):
                // Flat 68x68m lush green meadow + wide 32-42m crystal AAA river (STRICTLY below water_z — zero land in river!)
                // + rolling verdant green hills with 3-species treegen woodland (Spruce, Pine, Birch)
                const float cx = streamCenterX(ly);
                const float dcx_dly = (streamCenterX(ly + 1.0f) - streamCenterX(ly - 1.0f)) * 0.5f;
                const float d_perp = std::fabs(lx - cx) / std::sqrt(1.0f + dcx_dly * dcx_dly);
                const float w_stream = streamHalfWidth(ly);

                // Smooth U-shaped riverbed strictly recessed below water level (never pokes above water!)
                const float channel_t = smootherstep(w_stream + 4.5f, w_stream * 0.15f, d_perp);
                const float water_t   = smootherstep(w_stream + 2.5f, w_stream - 0.5f, d_perp);
                stream_water_mask[idx] = water_t;

                // Subtle underwater depth variation (always strictly underwater inside channel!)
                const float bed_var = (cpuFbm(lx * 0.045f, ly * 0.045f, 3) - 0.5f) * 0.45f;
                const float river_bed_z = -0.35f - channel_t * (3.10f + bed_var);

                // Land hills ONLY exist strictly outside the river banks (d_perp > w_stream + 3.5m)
                const float bank_clear  = smootherstep(w_stream + 3.5f, w_stream + 38.0f, d_perp);
                const float slope_blend = smootherstep(0.0f, 44.0f, d_flat) * bank_clear;
                const float peak_blend  = smootherstep(195.0f, 430.0f, d_flat) * bank_clear;

                const float green_hills = std::max(0.0f, cpuFbm(sx * 0.0050f + 5.1f, sy * 0.0050f - 2.2f, 5) - 0.16f) * 26.0f;
                const float far_peaks   = std::pow(std::clamp(cpuRidged(sx * 0.0036f + 1.2f, sy * 0.0036f + 7.1f, 4), 0.0f, 1.35f), 1.28f) * 82.0f;
                const float land_h      = (slope_blend * green_hills + peak_blend * far_peaks) * (0.45f + 0.55f * intensity);

                // Blend seamlessly from land height down into the guaranteed-submerged riverbed
                h = land_h * (1.0f - channel_t) + river_bed_z * channel_t;
            } else if (biome_mode == 11) {
                // Snow Mountain River Valley (雪山河谷):
                // 80x80m lush green meadow (+1.8m above water) + wide 42m meandering river
                // + dramatic forested slopes -> granite cliffs -> snow-capped peaks starting right outside 42m!
                const float cx = 68.0f + std::sin(ly * 0.011f + 0.15f) * 34.0f + std::cos(ly * 0.005f + 1.1f) * 16.0f;
                const float d_perp = std::fabs(lx - cx);
                const float w_stream = 21.0f + 5.0f * std::sin(ly * 0.016f + 1.1f);

                const float channel_t = smootherstep(w_stream + 6.0f, w_stream * 0.15f, d_perp);
                const float water_t   = smootherstep(w_stream + 2.5f, w_stream - 0.5f, d_perp);
                stream_water_mask[idx] = water_t;

                const float bed_var = (cpuFbm(lx * 0.045f, ly * 0.045f, 3) - 0.5f) * 0.45f;
                const float river_bed_z = -0.55f - channel_t * (3.8f + bed_var);

                const float bank_clear = smootherstep(w_stream + 4.0f, w_stream + 32.0f, d_perp);
                const float slope_blend = smootherstep(6.0f, 48.0f, d_flat) * bank_clear;
                const float peak_blend  = smootherstep(34.0f, 165.0f, d_flat) * bank_clear;

                const float foothills = std::max(0.0f, cpuFbm(sx * 0.0065f + 5.1f, sy * 0.0065f - 2.2f, 5) - 0.12f) * 36.0f;
                const float alpine_peaks = std::pow(std::clamp(cpuRidged(sx * 0.0044f + 1.2f, sy * 0.0044f + 7.1f, 5), 0.0f, 1.35f), 1.22f) * 98.0f;
                const float meadow_h = 1.85f + cpuFbm(lx * 0.025f, ly * 0.025f, 2) * 0.35f;
                const float land_h = meadow_h + (slope_blend * foothills + peak_blend * alpine_peaks) * (0.55f + 0.45f * intensity);

                h = land_h * (1.0f - channel_t) + river_bed_z * channel_t;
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

            if (biome_mode == 7 || biome_mode == 11) {
                // Stream / Alpine Valley: R = stream water mask, G = riverside grass, B = cliff/boulder rock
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
uniform float u_sand_tint;
uniform float u_terrain_shade;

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

    // === 8: DESERT DUNES (沙漠 — Cinematic Sahara Wind-Carved Sand Ripples & Quartz Sparkle) ===
    if (u_biome_mode == 8 || u_biome_mode == 2) {
        // Domain-warped wind streamlines for natural curving desert sand ripples
        float wind_warp = fbm(wp * 0.045) * 4.5 + fbm(wp * 0.18) * 1.1;
        float fine_phase = wp.x * 5.8 + wp.y * 2.1 + wind_warp * 2.2;
        float med_phase  = wp.x * 1.45 - wp.y * 0.65 + wind_warp * 1.3;
        // Asymmetric wind-carved ripple profile (crisp crest + smooth trough)
        float rip_fine = pow(sin(fine_phase) * 0.5 + 0.5, 1.65);
        float rip_med  = sin(med_phase) * 0.5 + 0.5;
        // Slip-face smoothness: steep leeward dune faces have silky smooth sand (less ripple)
        float slip_smooth = smoothstep(0.10, 0.26, slope);
        float ripple_h = mix(rip_fine * 0.65 + rip_med * 0.35, rip_med * 0.25, slip_smooth);

        float dune_macro = fbm(wp * 0.016 + vec2(3.4, -1.7));
        float sand_grain = vnoise(wp * 34.0);
        float sparkle_a  = vnoise(wp * 26.0 + vec2(V.x, V.y) * 5.5);
        float sparkle_b  = vnoise(wp * 43.0 - vec2(V.y, V.x) * 4.0);
        float quartz_glint = smoothstep(0.76, 0.96, sparkle_a * sparkle_b);

        // Rich Sahara palette: blend smoothly from White Gypsum/Coral Sand (0.0) to Golden Sahara Sand (1.0)
        float st_t = clamp(u_sand_tint, 0.0, 1.0);
        vec3 sand_crest  = mix(vec3(0.96, 0.95, 0.92), vec3(0.95, 0.78, 0.52), st_t);
        vec3 sand_mid    = mix(vec3(0.89, 0.87, 0.83), vec3(0.84, 0.58, 0.31), st_t);
        vec3 sand_trough = mix(vec3(0.75, 0.73, 0.69), vec3(0.64, 0.40, 0.20), st_t);
        vec3 sand_albedo = mix(sand_trough, sand_mid, smoothstep(0.15, 0.75, dune_macro));
        sand_albedo = mix(sand_albedo, sand_crest, smoothstep(0.35, 0.92, ripple_h * 0.65 + clamp(local_h / 28.0, 0.0, 1.0) * 0.35));
        sand_albedo *= (0.94 + 0.12 * sand_grain);

        // Layered sandstone strata on steep mesa cliffs only (pale limestone <-> red sandstone)
        float strata_w = sin(v_world_pos.z * 1.35 + fbm(wp * 0.06) * 6.5) * 0.5 + 0.5;
        float strata_f = sin(v_world_pos.z * 4.2 + fbm(wp * 0.14) * 3.0) * 0.5 + 0.5;
        vec3 cliff_lo = mix(vec3(0.68, 0.66, 0.62), vec3(0.48, 0.24, 0.13), st_t);
        vec3 cliff_hi = mix(vec3(0.86, 0.84, 0.79), vec3(0.76, 0.47, 0.26), st_t);
        vec3 sandstone = mix(cliff_lo, cliff_hi, strata_w * 0.7 + strata_f * 0.3);
        sandstone *= mix(0.78, 1.08, fbm(wp * 0.18));

        float rock_blend = clamp(smoothstep(0.30, 0.48, slope), 0.0, 1.0);
        vec3 albedo = mix(sand_albedo, sandstone, max(rock_blend, w.z));

        // Crisp ripple normal perturbation (fades cleanly at long distance to prevent aliasing)
        float dist_atten = 1.0 - smoothstep(45.0, 180.0, cam_dist) * 0.75;
        float bump = (ripple_h * 0.62 + sand_grain * 0.10) * (1.0 - rock_blend) * dist_atten + (strata_w * 0.5 + strata_f * 0.3) * rock_blend;
        vec3 N = normalize(v_normal + vec3(dFdx(bump) * 1.15, dFdy(bump) * 1.15, 0.0));

        float ndotl = max(dot(N, L), 0.0);
        float wrap_l = clamp((dot(N, L) + 0.16) / 1.16, 0.0, 1.0);
        vec3 H = normalize(L + V);
        float NoH = max(dot(N, H), 0.0);
        float silky_spec = pow(NoH, 36.0) * (1.0 - rock_blend) * 0.26;
        float rim_fresnel = pow(1.0 - max(dot(N, V), 0.0), 3.2) * (1.0 - rock_blend);
        vec3 rim_glow = vec3(0.96, 0.76, 0.48) * rim_fresnel * (0.25 + 0.75 * ndotl) * 0.28;

        // Warm terracotta bounce light in shadow troughs + crisp sky fill
        vec3 shadow_amb = mix(vec3(0.44, 0.29, 0.22), u_horizon_color * 0.68 + vec3(0.18, 0.12, 0.06), N.z * 0.5 + 0.5);
        vec3 lit = albedo * (shadow_amb * 0.72 + u_sun_color * (0.12 + 1.18 * wrap_l))
                 + u_sun_color * (silky_spec + quartz_glint * 0.65 * (0.2 + 0.8 * ndotl) * (1.0 - rock_blend))
                 + rim_glow;

        vec3 fog_col = mix(u_horizon_color, vec3(0.90, 0.76, 0.56), 0.48);
        frag_color = vec4(applyAlpineFog(lit, cam_dist, fog_col, 480.0), 1.0);
        return;
    }

    // === 4/5: SWISS ALPINE MEADOW, 7: STREAM VALLEY (溪流), 9: AUTUMN PLAINS (秋天原野), 10: FOREST GLADE (森林) ===
    if (u_biome_mode == 4 || u_biome_mode == 5 || u_biome_mode == 7 || u_biome_mode == 9 || u_biome_mode == 10 || u_biome_mode == 11) {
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
            // Golden Barley Field (barley / 大麦田): olive-straw base -> ripe stalk -> sunlit champagne-gold ears
            col_deep = vec3(0.38, 0.30, 0.11);
            col_mid  = vec3(0.66, 0.54, 0.22);
            col_lit  = vec3(0.90, 0.80, 0.42);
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
            ? ((fract(fl_cell * 17.3) < 0.55) ? vec3(0.95, 0.86, 0.48) : vec3(0.88, 0.74, 0.34))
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
        vec3 albedo = mix(grass_albedo, earth_albedo, ((u_biome_mode == 7 || u_biome_mode == 11) ? 0.0 : w.x * 0.55));
        albedo = mix(albedo, rock_albedo, max(rock_blend, w.z));
        albedo *= clamp(u_terrain_shade, 0.35, 1.65);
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

        // === STREAM VALLEY (7): Sculpted Wet Cobble Riverbed + Underwater Sunlight Caustics ===
        // (The translucent FFXIV 4-cascade river surface is rendered in its own dedicated pass above this bed!)
        if ((u_biome_mode == 7 || u_biome_mode == 11) && (w.x > 0.02 || local_h < 0.08)) {
            float bed_m = max(smoothstep(0.02, 0.35, w.x), smoothstep(0.18, -0.25, local_h));
            float cobble1 = vnoise(wp * 3.2);
            float cobble2 = vnoise(wp * 8.5);
            float sand_bar = fbm(wp * 0.22);
            vec3 pebble_col = mix(vec3(0.14, 0.16, 0.16), vec3(0.42, 0.39, 0.34), cobble1 * 0.55 + cobble2 * 0.45);
            vec3 shoal_sand = vec3(0.46, 0.40, 0.29);
            vec3 bed_albedo = mix(pebble_col, shoal_sand, smoothstep(0.45, 0.78, sand_bar) * 0.55);
            // Wet bank darkening right around waterline
            float wet_dark = mix(1.0, 0.62, smoothstep(0.22, -0.05, local_h));
            vec3 bed_lit = bed_albedo * wet_dark * (sky_amb * 0.72 + u_sun_color * (0.25 + 0.95 * ndotl));

            // Underwater animated dual-layer sunlight caustics on submerged riverbed
            float sub_m = smoothstep(-0.08, -0.32, local_h);
            if (sub_m > 0.01) {
                vec2 c_uv1 = wp * 0.75 + vec2(0.0, -u_time * 0.95);
                vec2 c_uv2 = wp * 1.15 + vec2(u_time * 0.35, -u_time * 1.35);
                float caust = pow(clamp(1.0 - abs(vnoise(c_uv1) * 2.0 - 1.0), 0.0, 1.0), 4.0)
                            + pow(clamp(1.0 - abs(vnoise(c_uv2) * 2.0 - 1.0), 0.0, 1.0), 4.0) * 0.75;
                bed_lit += u_sun_color * vec3(0.65, 0.95, 0.92) * caust * 0.55 * sub_m * max(ndotl, 0.2);
            }
            lit = mix(lit, bed_lit, bed_m);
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
uniform float u_sand_tint;
uniform float u_terrain_shade;
uniform int u_cutout_count;
uniform vec4 u_cutout_xy_yaw[64]; // (cx, cy, cos(-yaw), sin(-yaw))
uniform vec2 u_cutout_half[64];   // (half_x, half_y)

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

    // Never grow 3D grass blades inside the river channel or submerged shoreline
    if ((u_biome_mode == 7 || u_biome_mode == 11) && ground_z < u_terrain_anchor.z + 0.05) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    // Never grow 3D grass blades through SL floors, platforms, or house footprints!
    for (int ci = 0; ci < u_cutout_count && ci < 64; ++ci) {
        vec4 co = u_cutout_xy_yaw[ci];
        vec2 d = world_xy - co.xy;
        vec2 loc = vec2(d.x * co.z - d.y * co.w, d.x * co.w + d.y * co.z);
        if (abs(loc.x) <= u_cutout_half[ci].x && abs(loc.y) <= u_cutout_half[ci].y) {
            gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
            return;
        }
    }

    float dist = length(world_xy - u_camera_pos.xy);
    float dist_fade = smoothstep(u_cell_size * float(u_grid_dim) * 0.49, u_cell_size * float(u_grid_dim) * 0.36, dist);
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

    float biome_h_mult = (u_biome_mode == 9) ? 1.55 : ((u_biome_mode == 6 || u_biome_mode == 8) ? 0.75 : 1.0);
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
uniform float u_sand_tint;
uniform float u_terrain_shade;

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
        // Golden Barley Field blades (pale honey-gold ears swaying over olive-straw stems)
        root_col = vec3(0.28, 0.22, 0.07);
        mid_col  = mix(vec3(0.60, 0.49, 0.19), vec3(0.74, 0.62, 0.26), v_color_var);
        tip_col  = mix(vec3(0.92, 0.82, 0.44), vec3(0.98, 0.90, 0.56), v_color_var);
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
uniform int u_species_id; // 0 = Spruce, 1 = Pine, 2 = Birch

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
    // Deterministic treegen species selection: 45% Spruce, 35% Pine, 20% Birch
    float sp_r = hash21(cell_f + vec2(331.3, 187.1));
    int cell_species = (sp_r < 0.45) ? 0 : ((sp_r < 0.80) ? 1 : 2);
    if (cell_species != u_species_id) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    vec2 rnd = hash22(cell_f);
    vec2 world_xy = (cell_f + 0.5 + (rnd - 0.5) * 0.78) * u_cell_size;

    // Map world_xy into terrain local space
    vec2 rel = world_xy - u_terrain_anchor.xy;
    vec2 local_xy = vec2(
        rel.x * u_terrain_cos_yaw + rel.y * u_terrain_sin_yaw,
       -rel.x * u_terrain_sin_yaw + rel.y * u_terrain_cos_yaw
    );

    // Keep the central >= 64x64m (70x70m margin) clearing open and clear of trees!
    if (max(abs(local_xy.x), abs(local_xy.y)) < 36.0) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }

    // Natural organic grove clustering (avoids artificial uniform grid wall of trees)
    float grove_keep = hash21(cell_f + vec2(211.7, 97.3));
    if (grove_keep > 0.68) {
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
    // Keep trees out of riverbeds, shorelines, and steep rock faces
    if (grass_mask < 0.55 || ground_z < u_terrain_anchor.z + 0.25) {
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
uniform int u_species_id; // 0 = Spruce, 1 = Pine, 2 = Birch

out vec4 frag_color;

void main()
{
    vec3 N = normalize(v_normal);
    vec3 L = normalize(u_sun_dir);
    float ndotl = clamp((dot(N, L) + 0.25) / 1.25, 0.0, 1.0);

    // Exact palettes ported from imago/src/viewer/terrain/treegen.ts
    vec3 albedo;
    if (v_part < 0.5) {
        if (u_species_id == 0) {
            albedo = vec3(0.294, 0.220, 0.165); // Spruce bark #4b382a
        } else if (u_species_id == 1) {
            albedo = vec3(0.361, 0.251, 0.173); // Pine bark #5c402c
        } else {
            // Silver Birch bark #d9d2c5 with subtle dark horizontal lenticel bands
            float band = smoothstep(0.74, 0.92, sin(v_world_pos.z * 9.5 + v_tint * 24.0) * 0.5 + 0.5);
            albedo = mix(vec3(0.851, 0.824, 0.773), vec3(0.24, 0.21, 0.19), band * 0.55);
        }
    } else {
        vec3 colA, colB;
        if (u_species_id == 0) {
            // Spruce: #1d472e -> #2c633b
            colA = vec3(0.114, 0.278, 0.180);
            colB = vec3(0.173, 0.388, 0.231);
        } else if (u_species_id == 1) {
            // Pine: #285432 -> #3b713d
            colA = vec3(0.157, 0.329, 0.196);
            colB = vec3(0.231, 0.443, 0.239);
        } else {
            // Birch: #568b3e -> #86a944
            colA = vec3(0.337, 0.545, 0.243);
            colB = vec3(0.525, 0.663, 0.267);
        }
        vec3 species_leaf = mix(colA, colB, v_tint);
        // Sunlit canopy top warmth + deep shaded lower branches
        albedo = mix(species_leaf * 0.78, species_leaf * 1.18 + vec3(0.03, 0.04, 0.0), smoothstep(0.15, 0.95, v_ht));
    }

    float ao = mix(0.54, 1.08, smoothstep(0.0, 0.78, v_ht));
    vec3 sky_amb = mix(u_horizon_color * 0.44, u_zenith_color * 0.65 + vec3(0.10, 0.15, 0.10), 0.55);
    vec3 lit = albedo * ao * (sky_amb * 0.78 + u_sun_color * ndotl * 1.18);

    float fog_t = 1.0 - exp(-pow(v_cam_dist / 420.0, 1.55));
    fog_t = clamp(fog_t * 0.84, 0.0, 0.84);
    vec3 fog_col = mix(mix(u_horizon_color, u_zenith_color, 0.22), vec3(0.42, 0.56, 0.54), 0.25);
    lit = mix(lit, fog_col, fog_t);
    lit = lit / (lit + vec3(0.22)) * 1.16;
    frag_color = vec4(clamp(lit, 0.0, 1.0), 1.0);
}
)GLSL";

// === 5-LAYER REAL-TIME RIVER WATER SHADER (biome = 7) ===
// 1. Depth-based coloring + riverbed pebbles + depth-weighted sky reflection
// 2. River-aligned (across, along) coordinate system following meandering bends
// 3. 9-tier flow speed zones (1.55x per tier, rigid translation + seamless cross-fade)
// 4. Dual-layer flow noise normal tilt + underwater riverbed stone refraction
// 5. 3-layer directional peak glints + Voronoi cellular equidistant caustic web
const char* kRiverVertexShader = R"GLSL(
#version 330 core

layout(location = 0) in vec4 a_local_uv;   // xy = local_xy on terrain, z = across (-1..1), w = along_meters
layout(location = 1) in vec3 a_flow_info;  // xy = local tangent flow direction, z = speed_tier (0..8)

uniform mat4 u_modelview;
uniform mat4 u_projection;
uniform vec3 u_terrain_anchor;
uniform vec2 u_terrain_size;
uniform float u_terrain_cos_yaw;
uniform float u_terrain_sin_yaw;
uniform sampler2D u_terrain_map; // RGBA32F: [world_z, nx, ny, grass_mask]
uniform float u_time;
uniform float u_wind_speed;

out vec3 v_world_pos;
out vec2 v_flow_uv;
out vec2 v_flow_dir;
out float v_depth;
out float v_bank_edge;
out float v_speed_tier;

void main()
{
    vec2 lxy = a_local_uv.xy;
    vec2 uv = (lxy + u_terrain_size * 0.5) / u_terrain_size;
    float bed_z = texture(u_terrain_map, clamp(uv, vec2(0.002), vec2(0.998))).x;

    // Water surface sits cleanly at anchor_z - 0.18m above the guaranteed-submerged riverbed
    float water_z = u_terrain_anchor.z - 0.18;
    float depth = water_z - bed_z;

    vec2 wxy = u_terrain_anchor.xy + vec2(
        lxy.x * u_terrain_cos_yaw - lxy.y * u_terrain_sin_yaw,
        lxy.x * u_terrain_sin_yaw + lxy.y * u_terrain_cos_yaw
    );
    vec2 wflow = normalize(vec2(
        a_flow_info.x * u_terrain_cos_yaw - a_flow_info.y * u_terrain_sin_yaw,
        a_flow_info.x * u_terrain_sin_yaw + a_flow_info.y * u_terrain_cos_yaw
    ));

    // Gentle macro surface undulation damped cleanly to 0 at shorelines
    float spd = max(u_wind_speed, 0.45);
    float damp = smoothstep(0.04, 0.55, depth);
    float f1 = a_local_uv.w * 0.42 - u_time * 1.9 * spd + a_local_uv.z * 1.6;
    float f2 = a_local_uv.w * 0.88 - u_time * 2.8 * spd - a_local_uv.z * 2.8;
    float wave_z = (sin(f1) * 0.022 + sin(f2) * 0.010) * damp;

    vec3 wpos = vec3(wxy, water_z + wave_z);
    v_world_pos = wpos;
    v_flow_uv = vec2(a_local_uv.z * 16.0, a_local_uv.w);
    v_flow_dir = wflow;
    v_depth = depth;
    v_bank_edge = abs(a_local_uv.z);
    v_speed_tier = a_flow_info.z;

    gl_Position = u_projection * u_modelview * vec4(wpos, 1.0);
}
)GLSL";

const char* kRiverFragmentShader = R"GLSL(
#version 330 core

in vec3 v_world_pos;
in vec2 v_flow_uv;
in vec2 v_flow_dir;
in float v_depth;
in float v_bank_edge;
in float v_speed_tier;

uniform vec3 u_camera_pos;
uniform vec3 u_sun_dir;
uniform vec3 u_sun_color;
uniform vec3 u_zenith_color;
uniform vec3 u_horizon_color;
uniform float u_time;
uniform float u_wind_speed;

out vec4 frag_color;

float hash21(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

vec2 hash22(vec2 p) {
    return vec2(hash21(p), hash21(p + vec2(37.2, 91.7)));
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
    for (int i = 0; i < 3; ++i) {
        v += a * vnoise(p);
        p = rot * p * 2.05 + vec2(17.1, 31.7);
        a *= 0.5;
    }
    return v;
}

// Layer 4: Dual-layer flow noise normal tilt evaluated with rigid translation (zero distortion)
vec2 dualNoiseSlope(vec2 uv, float shift) {
    vec2 uvA = uv * 0.42 - vec2(0.0, shift * 1.00);
    vec2 uvB = uv * 0.88 - vec2(shift * 0.14, shift * 1.48) + vec2(11.3, 5.7);
    float eps = 0.09;
    float aC = fbm(uvA);
    vec2 sA = vec2(fbm(uvA + vec2(eps, 0.0)) - aC, fbm(uvA + vec2(0.0, eps)) - aC) / eps;
    float bC = fbm(uvB);
    vec2 sB = vec2(fbm(uvB + vec2(eps, 0.0)) - bC, fbm(uvB + vec2(0.0, eps)) - bC) / eps;
    return sA * 0.24 + sB * 0.18;
}

// Smooth Gerstner macro swell in river-aligned coordinates
vec2 gerstnerSwellSlope(vec2 p, float shift, out float crest_h) {
    vec2 s = vec2(0.0);
    crest_h = 0.0;
    vec2 dirs[4] = vec2[4](
        normalize(vec2( 0.16,  0.98)),
        normalize(vec2(-0.24,  0.97)),
        normalize(vec2( 0.45,  0.89)),
        normalize(vec2(-0.50,  0.86))
    );
    float freqs[4] = float[4](0.46, 0.84, 1.42, 2.35);
    float amps[4]  = float[4](0.055, 0.036, 0.022, 0.013);
    for (int i = 0; i < 4; ++i) {
        float ph = dot(p, dirs[i]) * freqs[i] - shift * (1.25 + float(i) * 0.35) + float(i) * 1.57;
        s += dirs[i] * (amps[i] * freqs[i] * cos(ph));
        crest_h += sin(ph) * amps[i];
    }
    return s;
}

// Layer 5A: 3-layer directional wave peak glints (emerge, stretch, split, vanish — no particles)
float threeLayerWaveGlint(vec2 uv, float shift) {
    vec2 d1 = normalize(vec2( 0.24,  0.97));
    vec2 d2 = normalize(vec2(-0.38,  0.92));
    vec2 d3 = normalize(vec2( 0.62,  0.78));
    float w1 = vnoise(vec2(dot(uv, d1) * 1.35 - shift * 1.15, dot(uv, vec2(-d1.y, d1.x)) * 0.75));
    float w2 = vnoise(vec2(dot(uv, d2) * 2.15 - shift * 1.65, dot(uv, vec2(-d2.y, d2.x)) * 1.15) + vec2(7.3, 2.1));
    float w3 = vnoise(vec2(dot(uv, d3) * 3.40 - shift * 2.25, dot(uv, vec2(-d3.y, d3.x)) * 1.60) + vec2(15.7, 9.4));
    float sum_peak = (w1 + w2 + w3) * 0.3333;
    // Extract only the sharpest constructive-interference wave peaks
    return pow(smoothstep(0.66, 0.90, sum_peak), 2.4);
}

// Layer 5B: True Voronoi cellular equidistant caustic web (drifting points -> writhing bright net)
float voronoiCaustic(vec2 p, float t) {
    vec2 n = floor(p);
    vec2 f = fract(p);
    float d1 = 8.0;
    float d2 = 8.0;
    for (int j = -1; j <= 1; ++j) {
        for (int i = -1; i <= 1; ++i) {
            vec2 g = vec2(float(i), float(j));
            vec2 o = hash22(n + g);
            // Smoothly drifting Voronoi seed points
            o = 0.5 + 0.42 * sin(t * 0.85 + 6.28318 * o);
            vec2 r = g + o - f;
            float d = dot(r, r);
            if (d < d1) {
                d2 = d1;
                d1 = d;
            } else if (d < d2) {
                d2 = d;
            }
        }
    }
    // Equidistant ridge between two nearest Voronoi cells -> crisp luminous caustic net!
    float edge = sqrt(d2) - sqrt(d1);
    return pow(1.0 - smoothstep(0.0, 0.24, edge), 2.6);
}

// Organic shoreline & rapids foam
float organicFoamPattern(vec2 uv, float shift) {
    vec2 p = uv * 0.45 - vec2(0.0, shift * 0.65);
    vec2 warp = vec2(fbm(p * 0.6), fbm(p * 0.6 + vec2(4.7, 2.3)));
    vec2 wp = p + (warp - 0.5) * 1.8;
    float f1 = smoothstep(0.40, 0.78, fbm(wp * 1.05));
    float f2 = smoothstep(0.38, 0.76, fbm(wp * 2.20));
    return clamp(f1 * 0.58 + f2 * 0.42, 0.0, 1.0);
}

void main()
{
    if (v_depth <= -0.02) {
        discard;
    }

    float depth = max(v_depth, 0.0);
    vec3 V = normalize(u_camera_pos - v_world_pos);
    vec3 L = normalize(u_sun_dir);
    float cam_dist = length(u_camera_pos - v_world_pos);
    float spd = max(u_wind_speed, 0.55);
    float t = u_time * spd;
    float dist_fade = 1.0 - smoothstep(45.0, 260.0, cam_dist) * 0.62;

    // Layer 3: 9-tier flow speed zones (each tier 1.55x faster, rigid translation + seamless cross-fade)
    float tier0 = floor(clamp(v_speed_tier, 0.0, 8.0));
    float tier1 = min(tier0 + 1.0, 8.0);
    float tier_blend = smoothstep(0.12, 0.88, fract(clamp(v_speed_tier, 0.0, 7.999)));
    float shift0 = t * (0.28 * pow(1.55, tier0));
    float shift1 = t * (0.28 * pow(1.55, tier1));

    // Layer 2 + 4: River-aligned dual-layer noise + Gerstner normal tilt (cross-faded across speed tiers)
    float crest0 = 0.0, crest1 = 0.0;
    vec2 slope0 = dualNoiseSlope(v_flow_uv, shift0) + gerstnerSwellSlope(v_flow_uv, shift0, crest0);
    vec2 slope1 = dualNoiseSlope(v_flow_uv + vec2(4.3, 1.7), shift1) + gerstnerSwellSlope(v_flow_uv, shift1, crest1);
    vec2 tot_slope = mix(slope0, slope1, tier_blend);
    float crest_h = mix(crest0, crest1, tier_blend);

    float slope_amp = mix(0.50, 1.0, smoothstep(0.05, 0.65, depth)) * dist_fade;
    tot_slope *= slope_amp;
    vec2 right_dir = vec2(v_flow_dir.y, -v_flow_dir.x);
    vec3 N = normalize(vec3(-(right_dir * tot_slope.x + v_flow_dir * tot_slope.y), 1.0));

    // Layer 1 + 4: Refracted riverbed stones/pebbles (wobbling via surface normal tilt!)
    vec2 refr_wp = v_world_pos.xy + N.xy * clamp(depth * 0.45, 0.05, 0.68);
    float pebble_lg = vnoise(refr_wp * 1.9);
    float pebble_sm = vnoise(refr_wp * 5.8);
    float stone_m = smoothstep(0.46, 0.78, pebble_lg * 0.60 + pebble_sm * 0.40);
    vec3 sand_bed = mix(vec3(0.54, 0.47, 0.36), vec3(0.76, 0.68, 0.52), fbm(refr_wp * 0.32));
    vec3 stone_col = mix(vec3(0.24, 0.25, 0.24), vec3(0.44, 0.42, 0.37), pebble_sm);
    vec3 bed_col = mix(sand_bed, stone_col, stone_m * 0.68);

    // Layer 5B: Voronoi cellular caustic net dancing on the refracted riverbed (cross-faded across tiers)
    vec2 c_uv0 = v_flow_uv * 0.48 - vec2(0.0, shift0 * 0.55) + N.xy * 0.55;
    vec2 c_uv1 = v_flow_uv * 0.48 - vec2(0.0, shift1 * 0.55) + N.xy * 0.55 + vec2(2.7, 1.3);
    float caustic = mix(voronoiCaustic(c_uv0, t), voronoiCaustic(c_uv1, t), tier_blend) * exp(-depth * 0.48);
    vec3 sunlit_bed = bed_col * (0.48 + 0.76 * max(L.z, 0.22))
                    + u_sun_color * vec3(0.62, 0.98, 0.95) * caustic * 1.15;

    // Layer 1: Depth-based Beer-Lambert extinction (shallow reveals stones -> deep rich blue/teal)
    vec3 transmittance = exp(-depth * vec3(1.18, 0.38, 0.24));
    vec3 shallow_col = vec3(0.06, 0.62, 0.64);
    vec3 deep_col    = vec3(0.015, 0.16, 0.32);
    vec3 volume_col  = mix(shallow_col, deep_col, smoothstep(0.30, 2.5, depth));
    vec3 refracted   = sunlit_bed * transmittance + volume_col * (1.0 - transmittance) * (0.50 + 0.66 * max(L.z, 0.2));

    // Backlit subsurface turquoise glow in crests
    float sss_view = pow(max(dot(V, -L + N * 0.45), 0.0), 3.4);
    vec3 sss_col = vec3(0.07, 0.72, 0.68) * u_sun_color * (sss_view * 0.52 + smoothstep(0.01, 0.10, crest_h) * 0.24) * smoothstep(0.18, 1.2, depth);

    // Layer 1: Sky & cloud reflection weighted by both Fresnel and water depth (deeper = stronger reflection)
    float NoV = max(dot(N, V), 0.001);
    float fresnel = 0.02 + 0.98 * pow(1.0 - NoV, 5.0);
    float depth_refl_w = mix(0.28, 1.0, smoothstep(0.06, 1.45, depth));
    vec3 R = reflect(-V, N);
    float sky_t = pow(clamp(R.z, 0.0, 1.0), 0.52);
    vec3 sky_refl = mix(u_horizon_color * 1.08, u_zenith_color * 1.24, sky_t);
    float cloud_r = smoothstep(0.48, 0.80, fbm(R.xy / max(R.z + 0.18, 0.18) * 1.4 + vec2(t * 0.02, 0.0)));
    sky_refl = mix(sky_refl, mix(vec3(0.95, 0.97, 1.0), u_sun_color, 0.25), cloud_r * 0.36 * smoothstep(0.05, 0.35, R.z));
    vec3 bank_refl = vec3(0.08, 0.24, 0.11) * (0.55 + 0.45 * max(L.z, 0.2));
    float bank_m = smoothstep(0.55, 0.98, v_bank_edge) * (1.0 - smoothstep(0.06, 0.38, R.z));
    vec3 env_refl = mix(sky_refl, bank_refl, bank_m * 0.45);

    // Layer 5A: 3-layer directional peak glints + GGX sun specular
    vec3 H = normalize(L + V);
    float NoH = max(dot(N, H), 0.0);
    float NoL = max(dot(N, L), 0.0);
    float spec_tight = pow(NoH, 420.0) * 4.0;
    float spec_broad = pow(NoH, 46.0) * 0.35;
    float glint0 = threeLayerWaveGlint(v_flow_uv, shift0);
    float glint1 = threeLayerWaveGlint(v_flow_uv + vec2(5.1, 2.9), shift1);
    float wave_glint = mix(glint0, glint1, tier_blend) * (0.45 + 1.85 * pow(NoH, 16.0));
    vec3 sun_glint = u_sun_color * (spec_tight + spec_broad + wave_glint) * smoothstep(0.02, 0.20, L.z) * (0.35 + 0.65 * NoL);

    float refl_factor = clamp((fresnel * 0.90 + 0.05) * depth_refl_w, 0.0, 0.94);
    vec3 water_col = mix(refracted + sss_col, env_refl, refl_factor) + sun_glint;

    // Shoreline & fast-tier rapids foam
    float foam_pat = mix(organicFoamPattern(v_flow_uv, shift0), organicFoamPattern(v_flow_uv + vec2(3.1, 1.9), shift1), tier_blend);
    float shore_foam = smoothstep(0.36, 0.03, depth) * smoothstep(0.28, 0.72, foam_pat);
    float rapids_boost = smoothstep(4.5, 7.8, v_speed_tier) * 0.45;
    float riffle_foam = (smoothstep(0.04, 0.12, crest_h) + rapids_boost) * smoothstep(0.50, 0.84, foam_pat) * 0.55;
    float foam_m = clamp(shore_foam * 0.88 + riffle_foam, 0.0, 0.88);
    vec3 foam_col = mix(vec3(0.86, 0.94, 0.98), vec3(0.99, 0.99, 1.00), max(L.z, 0.3)) * (0.68 + 0.42 * u_sun_color);
    water_col = mix(water_col, foam_col, foam_m);

    // Atmospheric haze + silky shoreline feather
    float fog_t = 1.0 - exp(-pow(cam_dist / 520.0, 1.55));
    fog_t = clamp(fog_t * 0.82, 0.0, 0.82);
    vec3 fog_col = mix(u_horizon_color, u_zenith_color, 0.22);
    water_col = mix(water_col, fog_col, fog_t);
    water_col = water_col / (water_col + vec3(0.22)) * 1.16;

    float alpha = clamp(smoothstep(0.0, 0.14, depth) * (0.86 + 0.14 * fresnel + foam_m * 0.25), 0.0, 0.97);
    frag_color = vec4(clamp(water_col, 0.0, 1.0), alpha);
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

struct RiverVertex {
    float lx, ly, across, along;
    float fx, fy, speed_tier;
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
    GLint u_sand_tint = -1;
    GLint u_terrain_shade = -1;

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
    GLint g_cutout_count = -1;
    GLint g_cutout_xy_yaw = -1;
    GLint g_cutout_half = -1;
    int cutout_count = 0;
    float cutout_xy_yaw[64 * 4] = {};
    float cutout_half[64 * 2] = {};

    // 3D Instanced Treegen Woodland Forest resources (Spruce, Pine, Birch)
    GLuint tree_program = 0;
    bool attempted_tree_init = false;
    GLuint tree_vao[3] = {0, 0, 0};
    GLuint tree_vbo[3] = {0, 0, 0};
    GLuint tree_ebo[3] = {0, 0, 0};
    GLsizei tree_index_count[3] = {0, 0, 0};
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
    GLint t_species_id = -1;
    GLint t_sun_dir = -1;
    GLint t_sun_color = -1;
    GLint t_zenith_color = -1;
    GLint t_horizon_color = -1;

    // FFXIV-Level 4-Cascade River Water resources (Creek Valley biome = 7)
    GLuint river_program = 0;
    bool attempted_river_init = false;
    GLuint river_vao = 0;
    GLuint river_vbo = 0;
    GLuint river_ebo = 0;
    GLsizei river_index_count = 0;
    GLint r_modelview = -1;
    GLint r_projection = -1;
    GLint r_camera_pos = -1;
    GLint r_terrain_anchor = -1;
    GLint r_terrain_size = -1;
    GLint r_terrain_cos_yaw = -1;
    GLint r_terrain_sin_yaw = -1;
    GLint r_terrain_map = -1;
    GLint r_time = -1;
    GLint r_wind_speed = -1;
    GLint r_sun_dir = -1;
    GLint r_sun_color = -1;
    GLint r_zenith_color = -1;
    GLint r_horizon_color = -1;

    // Live tuning & environment
    int biome_mode = 0;
    float grass_height = 0.44f;
    float wind_speed = 1.0f;
    float flower_density = 0.40f;
    float slope_intensity = 1.0f;
    float sand_tint = 0.85f;
    float terrain_shade = 1.0f;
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
    st.u_sand_tint      = glGetUniformLocation(prog, "u_sand_tint");
    st.u_terrain_shade  = glGetUniformLocation(prog, "u_terrain_shade");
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
    st.g_cutout_count    = glGetUniformLocation(prog, "u_cutout_count");
    st.g_cutout_xy_yaw   = glGetUniformLocation(prog, "u_cutout_xy_yaw");
    st.g_cutout_half     = glGetUniformLocation(prog, "u_cutout_half");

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
    if (st.tree_program != 0 && st.tree_vao[0] != 0) return true;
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
    st.t_species_id      = glGetUniformLocation(prog, "u_species_id");
    st.t_sun_dir         = glGetUniformLocation(prog, "u_sun_dir");
    st.t_sun_color       = glGetUniformLocation(prog, "u_sun_color");
    st.t_zenith_color    = glGetUniformLocation(prog, "u_zenith_color");
    st.t_horizon_color   = glGetUniformLocation(prog, "u_horizon_color");

    // Port all 3 real treegen species from imago/src/viewer/terrain/treegen.ts:
    //   0 = Spruce (tapered trunk + 4 layered alpine conifer cones)
    //   1 = Pine   (tall trunk + 3 flattened asymmetric crown clusters)
    //   2 = Birch  (slender silver-bark trunk + side branch + 3 airy rounded puffs)
    constexpr float kTwoPi = 6.283185307f;
    constexpr float kPi    = 3.1415926535f;

    auto uploadSpeciesMesh = [&](int sp, const std::vector<TreeVertex>& verts, const std::vector<uint16_t>& idx) {
        glGenVertexArrays(1, &st.tree_vao[sp]);
        glBindVertexArray(st.tree_vao[sp]);

        glGenBuffers(1, &st.tree_vbo[sp]);
        glBindBuffer(GL_ARRAY_BUFFER, st.tree_vbo[sp]);
        glBufferData(GL_ARRAY_BUFFER, verts.size() * sizeof(TreeVertex), verts.data(), GL_STATIC_DRAW);

        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(TreeVertex), reinterpret_cast<void*>(0));
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(TreeVertex), reinterpret_cast<void*>(3 * sizeof(float)));
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(TreeVertex), reinterpret_cast<void*>(6 * sizeof(float)));

        glGenBuffers(1, &st.tree_ebo[sp]);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, st.tree_ebo[sp]);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, idx.size() * sizeof(uint16_t), idx.data(), GL_STATIC_DRAW);
        st.tree_index_count[sp] = static_cast<GLsizei>(idx.size());
    };

    auto addCylinder = [](std::vector<TreeVertex>& verts, std::vector<uint16_t>& idx,
                          float x0, float y0, float z0, float r0,
                          float x1, float y1, float z1, float r1, int segs, float max_h) {
        const uint16_t base_v = static_cast<uint16_t>(verts.size());
        for (int i = 0; i < segs; ++i) {
            float a = kTwoPi * static_cast<float>(i) / static_cast<float>(segs);
            float c = std::cos(a), s = std::sin(a);
            verts.push_back({x0 + c * r0, y0 + s * r0, z0, c, s, 0.0f, 0.0f, std::clamp(z0 / max_h, 0.0f, 1.0f)});
            verts.push_back({x1 + c * r1, y1 + s * r1, z1, c, s, 0.0f, 0.0f, std::clamp(z1 / max_h, 0.0f, 1.0f)});
        }
        for (int i = 0; i < segs; ++i) {
            int j = (i + 1) % segs;
            uint16_t b0 = base_v + static_cast<uint16_t>(i * 2);
            uint16_t t0 = b0 + 1;
            uint16_t b1 = base_v + static_cast<uint16_t>(j * 2);
            uint16_t t1 = b1 + 1;
            idx.push_back(b0); idx.push_back(b1); idx.push_back(t0);
            idx.push_back(b1); idx.push_back(t1); idx.push_back(t0);
        }
    };

    auto addConeTier = [](std::vector<TreeVertex>& verts, std::vector<uint16_t>& idx,
                          float z_base, float height, float radius, int segs,
                          float ao_lo, float ao_hi, float phase) {
        const uint16_t base_v = static_cast<uint16_t>(verts.size());
        const float z_tip = z_base + height;
        const float slope_len = std::hypot(radius, height);
        const float nr = height / std::max(slope_len, 1e-4f);
        const float nz = radius / std::max(slope_len, 1e-4f);
        // Apex vertex
        verts.push_back({0.0f, 0.0f, z_tip, 0.0f, 0.0f, 1.0f, 1.0f, ao_hi});
        // Base skirt ring with subtle organic branch lobing
        for (int i = 0; i < segs; ++i) {
            float a = kTwoPi * static_cast<float>(i) / static_cast<float>(segs);
            float lobe = 1.0f + 0.10f * std::sin(a * 4.0f + phase);
            float c = std::cos(a), s = std::sin(a);
            float dz = -0.18f * (lobe - 1.0f) * height;
            verts.push_back({c * radius * lobe, s * radius * lobe, z_base + dz, c * nr, s * nr, nz, 1.0f, ao_lo});
        }
        for (int i = 0; i < segs; ++i) {
            int j = (i + 1) % segs;
            idx.push_back(base_v);
            idx.push_back(base_v + 1 + static_cast<uint16_t>(i));
            idx.push_back(base_v + 1 + static_cast<uint16_t>(j));
        }
    };

    auto addFoliagePuff = [](std::vector<TreeVertex>& verts, std::vector<uint16_t>& idx,
                             float cx, float cy, float cz, float rx, float ry, float rz,
                             float z_min, float z_max, int rings, int sectors) {
        const uint16_t base_v = static_cast<uint16_t>(verts.size());
        const float z_span = std::max(0.01f, z_max - z_min);
        for (int r = 0; r <= rings; ++r) {
            float phi = kPi * static_cast<float>(r) / static_cast<float>(rings) - kPi * 0.5f;
            float cp = std::cos(phi), sp = std::sin(phi);
            for (int s = 0; s <= sectors; ++s) {
                float th = kTwoPi * static_cast<float>(s) / static_cast<float>(sectors);
                float ct = std::cos(th), st_v = std::sin(th);
                float lobe = 1.0f + 0.13f * std::sin(th * 3.0f + cx * 1.7f) * std::cos(phi * 2.0f + cy * 1.3f);
                float nx = cp * ct;
                float ny = cp * st_v;
                float nz = sp;
                float px = cx + nx * rx * lobe;
                float py = cy + ny * ry * lobe;
                float pz = cz + nz * rz * lobe;
                float ht = std::clamp(((pz - z_min) / z_span) * 0.72f + (nz * 0.5f + 0.5f) * 0.28f, 0.0f, 1.0f);
                verts.push_back({px, py, pz, nx, ny, nz, 1.0f, ht});
            }
        }
        const uint16_t stride = static_cast<uint16_t>(sectors + 1);
        for (int r = 0; r < rings; ++r) {
            for (int s = 0; s < sectors; ++s) {
                uint16_t i0 = base_v + static_cast<uint16_t>(r) * stride + static_cast<uint16_t>(s);
                uint16_t i1 = i0 + 1;
                uint16_t i2 = i0 + stride;
                uint16_t i3 = i2 + 1;
                idx.push_back(i0); idx.push_back(i1); idx.push_back(i2);
                idx.push_back(i1); idx.push_back(i3); idx.push_back(i2);
            }
        }
    };

    GLint prev_vao = 0, prev_ab = 0, prev_eb = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_ab);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prev_eb);

    // Species 0: Treegen Spruce (4 layered alpine conifer cones)
    {
        std::vector<TreeVertex> verts;
        std::vector<uint16_t> idx;
        addCylinder(verts, idx, 0.0f, 0.0f, 0.0f, 0.29f,  0.0f, 0.0f, 4.5f, 0.13f, 7, 10.2f);
        addConeTier(verts, idx, 2.00f, 3.75f, 2.65f, 10, 0.20f, 0.58f, 0.0f);
        addConeTier(verts, idx, 4.10f, 3.35f, 2.18f, 10, 0.36f, 0.74f, 0.8f);
        addConeTier(verts, idx, 6.15f, 2.95f, 1.56f,  9, 0.54f, 0.88f, 1.6f);
        addConeTier(verts, idx, 7.95f, 2.15f, 0.90f,  8, 0.72f, 1.00f, 2.4f);
        uploadSpeciesMesh(0, verts, idx);
    }

    // Species 1: Treegen Pine (tall trunk + 3 flattened asymmetric crown clusters)
    {
        std::vector<TreeVertex> verts;
        std::vector<uint16_t> idx;
        addCylinder(verts, idx, 0.0f, 0.0f, 0.0f, 0.32f,  0.08f, 0.03f, 6.45f, 0.16f, 7, 8.6f);
        addCylinder(verts, idx, 0.04f, 0.02f, 4.60f, 0.14f, -0.78f, 0.48f, 5.75f, 0.07f, 5, 8.6f);
        addFoliagePuff(verts, idx,  0.18f, -0.06f, 6.30f, 2.38f, 2.16f, 1.22f, 4.6f, 8.4f, 5, 8);
        addFoliagePuff(verts, idx, -0.88f,  0.56f, 5.68f, 1.80f, 1.65f, 0.94f, 4.6f, 8.4f, 5, 8);
        addFoliagePuff(verts, idx,  0.68f,  0.44f, 7.18f, 1.58f, 1.66f, 0.90f, 4.6f, 8.4f, 5, 8);
        uploadSpeciesMesh(1, verts, idx);
    }

    // Species 2: Treegen Birch (slender white-bark trunk + forked branch + 3 airy rounded puffs)
    {
        std::vector<TreeVertex> verts;
        std::vector<uint16_t> idx;
        addCylinder(verts, idx, 0.0f, 0.0f, 0.0f, 0.20f,  0.04f, 0.02f, 5.50f, 0.10f, 7, 8.2f);
        addCylinder(verts, idx, 0.02f, 0.01f, 3.25f, 0.09f,  0.86f, 0.20f, 4.95f, 0.05f, 5, 8.2f);
        addFoliagePuff(verts, idx,  0.00f,  0.00f, 6.12f, 1.86f, 1.74f, 1.66f, 4.0f, 8.0f, 5, 9);
        addFoliagePuff(verts, idx,  1.12f,  0.30f, 5.25f, 1.38f, 1.26f, 1.14f, 4.0f, 8.0f, 5, 8);
        addFoliagePuff(verts, idx, -0.94f, -0.44f, 5.62f, 1.18f, 1.18f, 1.04f, 4.0f, 8.0f, 5, 8);
        uploadSpeciesMesh(2, verts, idx);
    }

    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prev_ab));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(prev_eb));
    return true;
}

bool ensureRiverProgram() {
    TerrainGlState& st = terrainGl();
    if (st.river_program != 0 && st.river_vao != 0) return true;
    if (st.attempted_river_init) return false;
    st.attempted_river_init = true;

    GLuint vs = compileTerrainStage(GL_VERTEX_SHADER, kRiverVertexShader, "RiverVS");
    GLuint fs = compileTerrainStage(GL_FRAGMENT_SHADER, kRiverFragmentShader, "RiverFS");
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
        LL_WARNS("InRealm") << "River shader link failed: " << log << LL_ENDL;
        glDeleteProgram(prog);
        return false;
    }

    st.river_program     = prog;
    st.r_modelview       = glGetUniformLocation(prog, "u_modelview");
    st.r_projection      = glGetUniformLocation(prog, "u_projection");
    st.r_camera_pos      = glGetUniformLocation(prog, "u_camera_pos");
    st.r_terrain_anchor  = glGetUniformLocation(prog, "u_terrain_anchor");
    st.r_terrain_size    = glGetUniformLocation(prog, "u_terrain_size");
    st.r_terrain_cos_yaw = glGetUniformLocation(prog, "u_terrain_cos_yaw");
    st.r_terrain_sin_yaw = glGetUniformLocation(prog, "u_terrain_sin_yaw");
    st.r_terrain_map     = glGetUniformLocation(prog, "u_terrain_map");
    st.r_time            = glGetUniformLocation(prog, "u_time");
    st.r_wind_speed      = glGetUniformLocation(prog, "u_wind_speed");
    st.r_sun_dir         = glGetUniformLocation(prog, "u_sun_dir");
    st.r_sun_color       = glGetUniformLocation(prog, "u_sun_color");
    st.r_zenith_color    = glGetUniformLocation(prog, "u_zenith_color");
    st.r_horizon_color   = glGetUniformLocation(prog, "u_horizon_color");

    // Build high-res meandering river ribbon mesh (28 across x 260 along 1000m valley)
    constexpr int kAcross = 28;
    constexpr int kAlong  = 260;
    std::vector<RiverVertex> verts;
    std::vector<uint32_t> idx;
    verts.reserve(static_cast<size_t>(kAcross + 1) * (kAlong + 1));
    idx.reserve(static_cast<size_t>(kAcross) * kAlong * 6);

    float along_dist = 0.0f;
    float prev_cx = streamCenterX(-500.0f);
    float prev_ly = -500.0f;

    for (int j = 0; j <= kAlong; ++j) {
        const float v = static_cast<float>(j) / static_cast<float>(kAlong);
        const float ly = -500.0f + v * 1000.0f;
        const float cx = streamCenterX(ly);
        const float hw = streamHalfWidth(ly) * 1.45f; // extends slightly into wet banks for seamless feathering

        if (j > 0) {
            along_dist += std::hypot(cx - prev_cx, ly - prev_ly);
        }
        prev_cx = cx;
        prev_ly = ly;

        // Tangent flow direction (flowing downstream toward -Y)
        const float dcx_dly = (streamCenterX(ly + 1.0f) - streamCenterX(ly - 1.0f)) * 0.5f;
        float fx = -dcx_dly;
        float fy = -1.0f;
        const float inv = 1.0f / std::max(std::hypot(fx, fy), 1e-5f);
        fx *= inv;
        fy *= inv;

        // Horizontal extrusion along X scaled by sec(theta) = sqrt(1 + dcx_dly^2)
        // prevents ribbon self-intersection on bends and matches riverbed d_perp 1:1.
        const float hw_x = hw * std::sqrt(1.0f + dcx_dly * dcx_dly);
        const float base_hw = streamHalfWidth(ly);
        // 9-tier speed zone (0..8): narrower channel = faster flow, wider = slower; center faster than banks
        const float width_fast = std::clamp((22.0f - base_hw) / 10.0f, 0.0f, 1.0f);

        for (int i = 0; i <= kAcross; ++i) {
            const float across = static_cast<float>(i) / static_cast<float>(kAcross) * 2.0f - 1.0f;
            const float lx = cx + across * hw_x;
            const float center_fast = 1.0f - 0.55f * (across * across);
            const float speed_tier = std::clamp(width_fast * 5.2f + center_fast * 2.8f, 0.0f, 8.0f);
            verts.push_back({lx, ly, across, along_dist, fx, fy, speed_tier});
        }
    }

    const uint32_t row_stride = static_cast<uint32_t>(kAcross + 1);
    for (int j = 0; j < kAlong; ++j) {
        for (int i = 0; i < kAcross; ++i) {
            uint32_t i0 = static_cast<uint32_t>(j) * row_stride + static_cast<uint32_t>(i);
            uint32_t i1 = i0 + 1;
            uint32_t i2 = i0 + row_stride;
            uint32_t i3 = i2 + 1;
            idx.push_back(i0); idx.push_back(i1); idx.push_back(i2);
            idx.push_back(i1); idx.push_back(i3); idx.push_back(i2);
        }
    }

    GLint prev_vao = 0, prev_ab = 0, prev_eb = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_ab);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prev_eb);

    glGenVertexArrays(1, &st.river_vao);
    glBindVertexArray(st.river_vao);

    glGenBuffers(1, &st.river_vbo);
    glBindBuffer(GL_ARRAY_BUFFER, st.river_vbo);
    glBufferData(GL_ARRAY_BUFFER, verts.size() * sizeof(RiverVertex), verts.data(), GL_STATIC_DRAW);

    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(RiverVertex), reinterpret_cast<void*>(0));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(RiverVertex), reinterpret_cast<void*>(4 * sizeof(float)));

    glGenBuffers(1, &st.river_ebo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, st.river_ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, idx.size() * sizeof(uint32_t), idx.data(), GL_STATIC_DRAW);
    st.river_index_count = static_cast<GLsizei>(idx.size());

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
    if (st.u_sand_tint >= 0) glUniform1f(st.u_sand_tint, st.sand_tint);
    if (st.u_terrain_shade >= 0) glUniform1f(st.u_terrain_shade, st.terrain_shade);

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
    const bool draw_3d_grass = (st.biome_mode == 1 || (st.biome_mode >= 4 && st.biome_mode <= 11))
                            && st.grass_height > 0.05f
                            && glDrawElementsInstanced != nullptr
                            && ensureGrassProgram();
    if (draw_3d_grass) {
        constexpr int kGrassGridDim = 192;
        constexpr float kGrassCellSize = 1.05f;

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
        if (st.g_cutout_count >= 0) {
            glUniform1i(st.g_cutout_count, st.cutout_count);
            if (st.cutout_count > 0) {
                if (st.g_cutout_xy_yaw >= 0) glUniform4fv(st.g_cutout_xy_yaw, st.cutout_count, st.cutout_xy_yaw);
                if (st.g_cutout_half >= 0)   glUniform2fv(st.g_cutout_half,   st.cutout_count, st.cutout_half);
            }
        }

        GLboolean prev_cull = glIsEnabled(GL_CULL_FACE);
        glDisable(GL_CULL_FACE);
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
        if (prev_cull) glEnable(GL_CULL_FACE);
    }

    // 3. Render GPU-Instanced Treegen-style Organic Woodland Trees (Creek Valley = 7; Forest Glade = 10 uses GLB plant models)
    if ((st.biome_mode == 7 || st.biome_mode == 11) && glDrawElementsInstanced != nullptr && ensureTreeProgram()) {
        constexpr int kTreeGridDim = 36; // 36x36 clustered groves around the 68x68m clearing & river valley
        constexpr float kTreeCellSize = 10.5f;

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
            for (int sp = 0; sp < 3; ++sp) {
                if (st.tree_vao[sp] == 0 || st.tree_index_count[sp] <= 0) continue;
                glUniform1i(st.t_species_id, sp);
                glBindVertexArray(st.tree_vao[sp]);
                glDrawElementsInstanced(
                    GL_TRIANGLES,
                    st.tree_index_count[sp],
                    GL_UNSIGNED_SHORT,
                    nullptr,
                    kTreeGridDim * kTreeGridDim
                );
            }
        }
    }

    // 4. Render FFXIV-Level 4-Cascade Translucent River Water (Creek Valley biome = 7)
    if ((st.biome_mode == 7 || st.biome_mode == 11) && ensureRiverProgram()) {
        LLGLState river_blend(GL_BLEND, GL_TRUE);
        gGL.blendFunc(LLRender::BF_SOURCE_ALPHA, LLRender::BF_ONE_MINUS_SOURCE_ALPHA);
        LLGLDepthTest river_depth(GL_TRUE, GL_FALSE, GL_LEQUAL);

        glUseProgram(st.river_program);
        glUniformMatrix4fv(st.r_modelview, 1, GL_FALSE, gGLModelView);
        glUniformMatrix4fv(st.r_projection, 1, GL_FALSE, gGLProjection);
        glUniform3f(st.r_camera_pos, camera_pos[0], camera_pos[1], camera_pos[2]);
        glUniform1f(st.r_time, t_sec);
        glUniform1f(st.r_wind_speed, st.wind_speed);
        glUniform3f(st.r_sun_dir, sun_dir.mV[VX], sun_dir.mV[VY], sun_dir.mV[VZ]);
        glUniform3f(st.r_sun_color, sun_r, sun_g, sun_b);
        glUniform3f(st.r_zenith_color, st.zenith_rgb[0], st.zenith_rgb[1], st.zenith_rgb[2]);
        glUniform3f(st.r_horizon_color, st.horizon_rgb[0], st.horizon_rgb[1], st.horizon_rgb[2]);
        glUniform1i(st.r_terrain_map, 0);

        glBindVertexArray(st.river_vao);
        glActiveTexture(GL_TEXTURE0);

        for (const auto& layer : built_layers_) {
            auto it = st.meshes.find(layer.scene_id);
            if (it == st.meshes.end() || it->second.height_tex == 0) {
                continue;
            }
            glBindTexture(GL_TEXTURE_2D, it->second.height_tex);
            glUniform3f(st.r_terrain_anchor, layer.anchor_position[0], layer.anchor_position[1], layer.anchor_position[2]);
            glUniform2f(st.r_terrain_size, layer.size_meters[0], layer.size_meters[1]);
            glUniform1f(st.r_terrain_cos_yaw, std::cos(layer.rotation_yaw_rad));
            glUniform1f(st.r_terrain_sin_yaw, std::sin(layer.rotation_yaw_rad));
            glDrawElements(GL_TRIANGLES, st.river_index_count, GL_UNSIGNED_INT, nullptr);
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
    terrainGl().biome_mode = std::clamp(biome_mode, 0, 11);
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

void setTerrainGrassCutoutsRaw(const float* xy_yaw_4f, const float* half_2f, int count) {
    auto& st = terrainGl();
    const int n = std::clamp(count, 0, 64);
    st.cutout_count = n;
    if (n > 0 && xy_yaw_4f && half_2f) {
        std::memcpy(st.cutout_xy_yaw, xy_yaw_4f, static_cast<size_t>(n) * 4 * sizeof(float));
        std::memcpy(st.cutout_half,   half_2f,   static_cast<size_t>(n) * 2 * sizeof(float));
    }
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

void setLiveSandTint(float t) {
    terrainGl().sand_tint = std::clamp(t, 0.0f, 1.0f);
}

float getLiveSandTint() {
    return terrainGl().sand_tint;
}

void setLiveTerrainShade(float s) {
    terrainGl().terrain_shade = std::clamp(s, 0.35f, 1.65f);
}

float getLiveTerrainShade() {
    return terrainGl().terrain_shade;
}

} // namespace hybridworld::inrealm
