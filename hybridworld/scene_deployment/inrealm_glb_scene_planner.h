#pragma once

#include "inrealm_deployment_types.h"
#include <cstdint>
#include <string>
#include <vector>

namespace hybridworld::scene_deployment {

struct ParsedGlbScene {
    std::string sha256_hex;
    std::vector<GlbSceneNodeSpec> nodes;
    std::vector<PbrMaterialSpec> materials;
    std::vector<std::string> warnings;
};

class GlbScenePlanner {
public:
    // SL engine limits (aligned with LLModel / SL mesh uploader constraints)
    static constexpr uint32_t kMaxSlVerticesPerMesh = 65536;
    static constexpr uint32_t kMaxSlFacesPerMesh = 8;
    static constexpr float kMaxSlPrimScaleMeters = 64.0f;
    static constexpr float kMinSlPrimScaleMeters = 0.01f;

    static std::string computeSha256Hex(const std::vector<uint8_t>& bytes);

    // Parses a GLB 2.0 container (JSON chunk + BIN chunk), validates self-containment,
    // computes world transforms across the node hierarchy, and extracts PBR materials.
    static bool parseGlb2(
        const std::vector<uint8_t>& glb_bytes,
        const std::string& expected_sha256,
        ParsedGlbScene& out_scene,
        std::string& out_error
    );

    // Applies hybrid deployment strategy:
    // - Repeated geometry_hash -> InstancedReuse (uploads mesh once, rezzes multiple objects)
    // - Oversized vertex/primitive count -> SplitByLimit
    // - Standard nodes -> IndividualObject with clamped SL scale [0.01m .. 64.0m]
    static std::vector<PlannedSlObject> buildDeploymentPlan(
        const ParsedGlbScene& scene,
        const std::array<float, 3>& region_anchor_pos
    );
};

} // namespace hybridworld::scene_deployment
