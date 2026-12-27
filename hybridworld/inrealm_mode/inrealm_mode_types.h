/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace hybridworld::inrealm {

// Operating mode for the Hybrid Viewer
enum class ViewerRenderMode {
    StandardSecondLife, // Normal SL Viewer behavior (all SL objects, avatars, terrain, and menus)
    InRealmParcelMode   // SL rules & ground walking preserved; outside-parcel objects/avatars hidden; InRealm Terrain & Water rendered
};

enum class ModeTransitionReason {
    UserManualEnable,
    UserManualExit,
    AutoEnterParcel,
    AutoLeaveParcel,
    AssetLoadFailureFallback
};

// State exposed to the SL Viewer HUD banner & top-bar menu ("World / HybridWorld -> InRealm Mode")
struct InRealmHudBannerState {
    bool show_banner{false};
    ViewerRenderMode current_mode{ViewerRenderMode::StandardSecondLife};
    std::string active_scene_title;
    std::string status_message;
    bool can_exit_immediately{true};
    bool can_reenter_manually{false};
};

// Parcel boundary & isolation policy
struct ParcelIsolationConfig {
    bool enabled{false};
    std::string active_parcel_uuid;
    int32_t active_parcel_local_id{-1};
    bool hide_outside_objects{true};
    bool hide_outside_avatars{true};
    // Always keep self avatar and HUD attachments visible
    std::string self_avatar_uuid;
};

// Three base PBR surface layers: Sand, Grass, Rock
struct TerrainPbrLayer {
    std::string name; // "sand" | "grass" | "rock"
    std::array<float, 4> base_color_factor{1.0f, 1.0f, 1.0f, 1.0f};
    float metallic_factor{0.0f};
    float roughness_factor{0.85f};
    float uv_tiling_meters{4.0f};
    std::vector<uint8_t> albedo_rgba;
    std::vector<uint8_t> normal_rgba;
    std::vector<uint8_t> orm_rgba;
    uint32_t tex_width{0};
    uint32_t tex_height{0};
};

// Visual-only airborne or ground-level Terrain Layer (no local physics collision)
struct TerrainLayerSpec {
    std::string scene_id;
    int revision_number{1};
    std::array<float, 3> anchor_position{0.0f, 0.0f, 0.0f}; // Arbitrary 3D position (supports high-altitude sky layers)
    std::array<float, 2> size_meters{256.0f, 256.0f};
    std::array<float, 2> height_range_meters{-10.0f, 50.0f};
    float skirt_depth_meters{8.0f}; // Downward edge skirt for floating sky islands

    uint32_t grid_width{0};
    uint32_t grid_height{0};
    std::vector<float> normalized_heights; // [0.0 .. 1.0], size = grid_width * grid_height

    // Optional RGBA splatmap (R=Sand, G=Grass, B=Rock). Auto-computed if empty.
    std::vector<std::array<float, 3>> splat_weights;

    TerrainPbrLayer sand_layer;
    TerrainPbrLayer grass_layer;
    TerrainPbrLayer rock_layer;

    // Explicitly false: Avatar walks only on native SL ground
    bool enable_local_collision{false};
};


 // Scene-root-local water geometry. All horizontal coordinates are metres in
 // the Imago scene-root X/Z plane; the Viewer converts to SL Z-up only at the
 // scene-to-render boundary. Do not store viewer/world coordinates here.
struct WaterPoint2D {
    float x{0.0f};
    float z{0.0f};
};

struct WaterPoint3D {
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
};

struct WaterSurfaceMaterialSpec {
    std::array<float, 4> shallow_color{0.18f, 0.68f, 0.72f, 0.65f};
    std::array<float, 4> deep_color{0.03f, 0.18f, 0.34f, 0.92f};
    std::array<float, 4> foam_color{0.82f, 0.94f, 0.96f, 0.85f};
    float opacity{0.85f};
    float wave_amplitude{0.12f};
    float wave_frequency{1.4f};
    float flow_speed{0.0f};
    float foam_intensity{0.0f};
};

struct LakeWaterBodySpec {
    std::string id;
    std::string name;
    WaterPoint2D center;
    float radius_meters{1.0f}; // Legacy/fallback bounds; polygon is authoritative when present.
    float elevation_meters{0.0f};
    float ripple_strength{0.0f};
    std::vector<WaterPoint2D> boundary_points;
    WaterSurfaceMaterialSpec material;
};

struct RiverWaterBodySpec {
    std::string id;
    std::string name;
    std::vector<WaterPoint2D> points;
    float width_meters{1.0f};
    float flow_speed{1.0f};
    float foam_intensity{0.0f};
    bool reverse_flow{false};
    WaterSurfaceMaterialSpec material;
};

struct WaterfallBodySpec {
    std::string id;
    std::string source_stream_id;
    WaterPoint3D top;
    WaterPoint3D bottom;
    float width_meters{1.0f};
    float flow_speed{1.0f};
    bool mist_enabled{true};
};

struct WaterCollisionShapeSpec {
    enum class Type { Polygon, SplineRibbon };
    Type type{Type::Polygon};
    std::string body_id;
    std::vector<WaterPoint2D> footprint;
    float surface_level_meters{0.0f};
    float depth_meters{0.0f};
};

struct WaterSystemSpec {
    bool ocean_enabled{true};
    bool ocean_horizon_fog{true};
    float ocean_level_meters{0.0f};
    WaterSurfaceMaterialSpec ocean_material;
    std::vector<LakeWaterBodySpec> lakes;
    std::vector<RiverWaterBodySpec> rivers;
    std::vector<WaterfallBodySpec> waterfalls;
};

struct WaterSystemInstance {
    std::string scene_id;
    std::array<float, 3> anchor_position{0.0f, 0.0f, 0.0f};
    WaterSystemSpec spec;
};

// Visual-only local Water Layer (supports multiple independent water levels across sky layers)
struct WaterLayerSpec {
    std::string scene_id;
    std::array<float, 3> anchor_position{0.0f, 0.0f, 0.0f};
    float local_water_level_offset{0.0f}; // Relative to anchor_position[2]
    std::array<float, 2> size_meters{256.0f, 256.0f};
    std::array<float, 4> shallow_color{0.18f, 0.68f, 0.72f, 0.65f};
    std::array<float, 4> deep_color{0.03f, 0.18f, 0.34f, 0.92f};
    float wave_amplitude{0.12f};
    float wave_frequency{1.4f};
    std::array<float, 2> flow_direction{1.0f, 0.35f};
};

} // namespace hybridworld::inrealm
