#pragma once

#include "inrealm_mode_types.h"
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace hybridworld::inrealm {

struct TerrainVertex {
    std::array<float, 3> position;
    std::array<float, 3> normal;
    std::array<float, 2> uv;
    std::array<float, 3> material_weights; // [sand, grass, rock] summing to 1.0
};

struct BuiltTerrainMesh {
    std::string scene_id;
    std::array<float, 3> anchor_position{0.0f, 0.0f, 0.0f};
    float rotation_yaw_rad{0.0f};
    std::array<float, 2> size_meters{256.0f, 256.0f};
    uint32_t grid_width{0};
    uint32_t grid_height{0};
    std::vector<TerrainVertex> vertices;
    std::vector<uint32_t> indices;
    // Packed RGBA32F lookup grid [world_z, normal_x, normal_y, grass_mask] for GPU 3D grass placement
    std::vector<float> height_normal_mask_rgba;
};

// Visual-only Terrain Renderer supporting multi-layer airborne & ground terrains,
// 3-material splat blending (Sand, Grass, Rock), Swiss Alpine Meadows & Sloped Hills,
// and GPU-instanced 3D wind-swaying grass blades + Alpine wildflowers.
class InRealmTerrainRenderer {
public:
    // Builds vertex/index buffers with normals, optional skirt, and 3-layer weights.
    // If spec.splat_weights is empty, automatically computes Sand/Grass/Rock weights
    // from local relative elevation (independent of global Z altitude) and surface slope.
    static BuiltTerrainMesh buildTerrainMesh(const TerrainLayerSpec& spec);

    void upsertLayer(const TerrainLayerSpec& spec);
    void removeLayer(const std::string& scene_id);
    void clearAll();

    // Invoked during SL Viewer world render pass using InRealm / SL sun & sky lighting
    void renderAllLayers(const std::array<float, 3>& camera_pos, double elapsed_seconds = 0.0);

    size_t activeLayerCount() const { return built_layers_.size(); }

private:
    std::vector<BuiltTerrainMesh> built_layers_;
};

// Biome & Base Scene live tuning APIs
// biome_mode:
//   0 = Default / Ocean
//   1 = Legacy Grassland
//   2 = Legacy Desert
//   3 = Legacy Snowfield
//   4 = Swiss Meadow (68x68m flat + gentle rolling pastures + 3D grass)
//   5 = Swiss Alpine Slopes (68x68m flat + sweeping alpine slopes/peaks + 3D grass)
//   6 = Alpine Snowfield (68x68m flat snow + drifts/peaks + ice sparkle)
//   7 = Stream Valley (68x68m flat meadow + crystal meandering alpine brook + 3D grass)
//   8 = Desert Dunes (68x68m flat courtyard + sculpted Sahara/Gobi sand dunes)
//   9 = Autumn Plains (68x68m flat golden meadow + rolling autumn hills + 3D golden grass)
//  10 = Forest Glade (68x68m open glade + 3D instanced alpine pine forest + ferns)
void setInRealmGroundBiome(int biome_mode);
int getInRealmGroundBiome();

void setLiveTerrainEnvironment(
    const float zenith[3],
    const float horizon[3],
    const float sun_col[3],
    const float sun_dir[3]);

void setLiveGrassHeight(float h);
float getLiveGrassHeight();

void setLiveGrassWind(float w);
float getLiveGrassWind();

void setLiveFlowerDensity(float f);
float getLiveFlowerDensity();

void setLiveSlopeIntensity(float s);
float getLiveSlopeIntensity();
void setLiveSandTint(float t);
float getLiveSandTint();
void setLiveTerrainShade(float s);
float getLiveTerrainShade();

// Generates a 1024x1024m base biome terrain with a guaranteed >= 64x64m (68x68m) flat walkable center.
TerrainLayerSpec buildBaseBiomeTerrainSpec(
    const std::string& scene_id,
    const std::array<float, 3>& anchor_pos,
    float yaw_rad,
    int biome_mode,
    float slope_intensity);

// Convenience wrapper for Swiss Meadow (4) / Swiss Alpine Slopes (5).
TerrainLayerSpec buildSwissAlpineTerrainSpec(
    const std::string& scene_id,
    const std::array<float, 3>& anchor_pos,
    float yaw_rad,
    bool sloped_alpine,
    float slope_intensity);

} // namespace hybridworld::inrealm
