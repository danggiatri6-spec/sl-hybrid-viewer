#pragma once

#include "inrealm_mode_types.h"
#include <string>
#include <vector>

namespace hybridworld::inrealm {

class InRealmWaterRenderer {
public:
    void upsertWaterLayer(const WaterLayerSpec& spec);
    void removeWaterLayer(const std::string& scene_id);
    void clearAll();

    // Renders translucent animated water surfaces at each layer's local Z water level
    void renderWaterLayers(double elapsed_seconds, const std::array<float, 3>& camera_pos);

    size_t activeWaterCount() const { return layers_.size(); }
    const std::vector<WaterLayerSpec>& layers() const { return layers_; }
    bool primaryWaterLevelZ(float& out_z) const;

private:
    std::vector<WaterLayerSpec> layers_;
};

// Registers a top-down GPU heightmap (R32F world Z, -1e5 = open water) baked from loaded GLB models.
// Water underneath GLB surfaces above water Z is discarded, and water touching GLB edges generates contact foam.
void setGlbHeightmapForWater(unsigned int tex_id, float center_x, float center_y, float half_extent);

// Registers the half-res offscreen planar reflection texture (RGBA16F linear) of GLB mountains & trees.
void setPlanarReflectionForWater(unsigned int tex_id, int vp_w, int vp_h);

void setLiveWaterLevelOffset(float offset_m);
float getLiveWaterLevelOffset();

} // namespace hybridworld::inrealm
