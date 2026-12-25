/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#pragma once

#include "inrealm_mode_types.h"
#include <string>
#include <vector>

namespace hybridworld::inrealm {

class InRealmTerrainRenderer;

// Must be called while the viewer's OpenGL context is current, before GL teardown.
void releaseInRealmWaterGpuResources();

struct WaterSurfaceHit {
    enum class Type { Ocean, Lake, River };
    Type type{Type::Ocean};
    std::string body_id;
    float surface_level_meters{0.0f};
    float flow_speed{0.0f};
};

class InRealmWaterRenderer {
public:
    void upsertWaterLayer(const WaterLayerSpec& spec);
    void upsertWaterSystem(const std::string& scene_id, const std::array<float, 3>& anchor_position,
                           const WaterSystemSpec& spec);
    void removeWaterLayer(const std::string& scene_id);
    void removeWaterSystem(const std::string& scene_id);
    void clearAll();

    // Renders translucent animated water surfaces at each layer's local Z water level
    void renderWaterLayers(double elapsed_seconds, const std::array<float, 3>& camera_pos,
                           const InRealmTerrainRenderer* terrain = nullptr);

    size_t activeWaterCount() const { return layers_.size(); }
    size_t activeWaterSystemCount() const { return systems_.size(); }
    const std::vector<WaterSystemInstance>& waterSystems() const { return systems_; }
    bool sampleWaterAt(const std::string& scene_id, float local_x, float local_z, WaterSurfaceHit& out_hit,
                       const InRealmTerrainRenderer* terrain = nullptr) const;
    const std::vector<WaterLayerSpec>& layers() const { return layers_; }

private:
    std::vector<WaterLayerSpec> layers_;
    std::vector<WaterSystemInstance> systems_;
};

} // namespace hybridworld::inrealm
