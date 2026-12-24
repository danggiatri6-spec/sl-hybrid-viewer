#pragma once

#include "inrealm_mode_types.h"
#include <string>
#include <vector>

namespace hybridworld::inrealm {

// Must be called while the viewer's OpenGL context is current, before GL teardown.
void releaseInRealmWaterGpuResources();

class InRealmWaterRenderer {
public:
    void upsertWaterLayer(const WaterLayerSpec& spec);
    void removeWaterLayer(const std::string& scene_id);
    void clearAll();

    // Renders translucent animated water surfaces at each layer's local Z water level
    void renderWaterLayers(double elapsed_seconds, const std::array<float, 3>& camera_pos);

    size_t activeWaterCount() const { return layers_.size(); }
    const std::vector<WaterLayerSpec>& layers() const { return layers_; }

private:
    std::vector<WaterLayerSpec> layers_;
};

} // namespace hybridworld::inrealm
