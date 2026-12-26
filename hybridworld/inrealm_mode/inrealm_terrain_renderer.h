/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#pragma once

#include "inrealm_mode_types.h"
#include <cstdint>
#include <string>
#include <vector>

namespace hybridworld::inrealm {

// Must be called while the viewer's OpenGL context is current, before GL teardown.
void releaseInRealmTerrainGpuResources();

struct TerrainVertex {
    std::array<float, 3> position;
    std::array<float, 3> normal;
    std::array<float, 2> uv;
    std::array<float, 3> material_weights; // [sand, grass, rock] summing to 1.0
};

struct BuiltTerrainMesh {
    std::string scene_id;
    uint32_t grid_width{0};
    uint32_t grid_height{0};
    std::vector<TerrainVertex> vertices;
    std::vector<uint32_t> indices;
};

// Visual-only Terrain Renderer supporting multi-layer airborne & ground terrains
// with 3-material splat blending (Sand, Grass, Rock). Does not alter SL ground collision.
class InRealmTerrainRenderer {
public:
    // Builds vertex/index buffers with normals, optional skirt, and 3-layer weights.
    // If spec.splat_weights is empty, automatically computes Sand/Grass/Rock weights
    // from local relative elevation (independent of global Z altitude) and surface slope.
    static BuiltTerrainMesh buildTerrainMesh(const TerrainLayerSpec& spec);

    void upsertLayer(const TerrainLayerSpec& spec);
    bool sampleHeightAt(const std::string& scene_id, float world_x, float world_y, float& out_world_z) const;
    void removeLayer(const std::string& scene_id);
    void clearAll();
    void processPendingGpuDeletes();

    // Invoked during SL Viewer translucent/opaque world render pass using SL native EEP sun/sky lighting
    void renderAllLayers(const std::array<float, 3>& camera_pos);

    size_t activeLayerCount() const { return built_layers_.size(); }

private:
    std::vector<BuiltTerrainMesh> built_layers_;
};

} // namespace hybridworld::inrealm
